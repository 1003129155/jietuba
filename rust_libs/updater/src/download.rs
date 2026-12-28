use crate::{
    contract::{self, AppVariant, Arch, DownloadArtifact, Release},
    fail, manifest, Result,
};
use reqwest::{header::RANGE, StatusCode};
use serde_json::Value;
use std::{
    fs,
    io::{Seek, SeekFrom, Write},
    path::Path,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};

/// 存放发布包的站点：`latest` 查最新版，`files` 后面接 `/标签/文件名`。
pub struct Host<'a> {
    pub latest: &'a str,
    pub files: &'a str,
}
/// GitHub 和它的镜像。镜像由别人维护，GitHub 连续失败才用。
pub const HOSTS: [Host; 2] = [
    Host {
        latest: "https://api.github.com/repos/1003129155/jietuba/releases/latest",
        files: "https://github.com/1003129155/jietuba/releases/download",
    },
    Host {
        latest: "https://gitee.com/api/v5/repos/lowvaluetarget/jietuba/releases/latest",
        files: "https://gitee.com/lowvaluetarget/jietuba/releases/download",
    },
];
impl Host<'_> {
    fn file(&self, tag: &str, name: &str) -> String {
        format!("{}/{tag}/{name}", self.files)
    }
}
/// 一个站点连续失败这么多次才换下一个。
pub const ATTEMPTS: u32 = 3;
fn page_url(tag: &str) -> String {
    format!("https://github.com/1003129155/jietuba/releases/tag/{tag}")
}
/// The release without a package: where nothing replaces the program, its page is offered instead.
pub fn parse_release_page(data: &Value, arch: Arch) -> Result<Release> {
    if data.get("draft").and_then(Value::as_bool) == Some(true)
        || data.get("prerelease").and_then(Value::as_bool) == Some(true)
    {
        return fail("release", "只支持公开稳定版本");
    }
    let tag = data
        .get("tag_name")
        .and_then(Value::as_str)
        .ok_or_else(|| crate::Error {
            code: "version",
            message: "Release 缺少版本号".into(),
        })?;
    contract::version(tag)?;
    Ok(Release {
        tag_name: tag.into(),
        title: data
            .get("name")
            .and_then(Value::as_str)
            .unwrap_or(tag)
            .chars()
            .take(500)
            .collect(),
        notes: data
            .get("body")
            .and_then(Value::as_str)
            .unwrap_or("")
            .chars()
            .take(12000)
            .collect(),
        url: page_url(tag),
        asset_name: String::new(),
        arch,
        artifact: DownloadArtifact {
            urls: Vec::new(),
            size: None,
        },
        published_at: data
            .get("published_at")
            .and_then(Value::as_str)
            .map(str::to_owned),
    })
}
/// Whether the release came with a package for macOS: some releases are for Windows only.
pub fn has_mac_package(data: &Value, tag: &str) -> bool {
    let name = contract::mac_asset_name(tag);
    data.get("assets")
        .and_then(Value::as_array)
        .is_some_and(|assets| assets.iter().any(|asset| asset["name"] == name.as_str()))
}
pub fn parse_release(data: &Value, arch: Arch, variant: AppVariant) -> Result<Release> {
    let mut release = parse_release_page(data, arch)?;
    let filename = variant.asset_name(&release.tag_name, arch);
    let assets = data
        .get("assets")
        .and_then(Value::as_array)
        .ok_or_else(|| crate::Error {
            code: "asset",
            message: "Release 没有下载包".into(),
        })?;
    let matches: Vec<_> = assets
        .iter()
        .filter(|a| a.get("name").and_then(Value::as_str) == Some(&filename))
        .collect();
    if matches.len() != 1 {
        return fail("asset", "Release 没有唯一匹配架构的下载包");
    }
    let url = matches[0]
        .get("browser_download_url")
        .and_then(Value::as_str)
        .ok_or_else(|| crate::Error {
            code: "asset",
            message: "下载地址缺失".into(),
        })?;
    contract::validate_url(url)?;
    release.asset_name = filename;
    release.artifact = DownloadArtifact {
        urls: vec![url.into()],
        size: matches[0].get("size").and_then(Value::as_u64),
    };
    Ok(release)
}
/// 连上后这么久收不到数据就断开，换下一次尝试或下一个源。
#[cfg(not(test))]
const STALL: Duration = Duration::from_secs(30);
#[cfg(test)]
const STALL: Duration = Duration::from_secs(4);
/// 一个文件在一个源上最多下这么久，太慢就换下一个。
#[cfg(not(test))]
const FILE_LIMIT: Duration = Duration::from_secs(900);
#[cfg(test)]
const FILE_LIMIT: Duration = Duration::from_secs(20);
pub fn client() -> Result<reqwest::Client> {
    let mut builder = reqwest::Client::builder()
        .user_agent("jietuba-updater")
        .connect_timeout(Duration::from_secs(10))
        .read_timeout(STALL)
        .timeout(FILE_LIMIT);
    if let Some(proxy) = crate::proxy::system() {
        builder = builder.proxy(proxy);
    }
    builder
        .build()
        .map_err(network)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn selects_the_installed_variant_and_architecture() {
        let tag = "release-2.2.0";
        let assets: Vec<_> = [AppVariant::Full, AppVariant::Lite].into_iter()
            .flat_map(|variant| [Arch::X64, Arch::Arm64].into_iter().map(move |arch| json!({
                "name": variant.asset_name(tag, arch),
                "browser_download_url": format!("https://example.com/{}", variant.asset_name(tag, arch)),
                "size": 123,
            }))).collect();
        let payload = json!({"tag_name": tag, "assets": assets});
        for variant in [AppVariant::Full, AppVariant::Lite] {
            for arch in [Arch::X64, Arch::Arm64] {
                let release = parse_release(&payload, arch, variant).unwrap();
                assert_eq!(release.asset_name, variant.asset_name(tag, arch));
                assert_eq!(release.arch, arch);
            }
        }
    }

    #[test]
    fn reports_when_the_release_was_published() {
        let tag = "release-2.2.0";
        let asset = json!({
            "name": AppVariant::Lite.asset_name(tag, Arch::X64),
            "browser_download_url": "https://example.com/lite.zip",
        });
        let published = json!({"tag_name": tag, "published_at": "2026-11-20T08:00:00Z", "assets": [asset]});
        let release = parse_release(&published, Arch::X64, AppVariant::Lite).unwrap();
        assert_eq!(release.published_at.as_deref(), Some("2026-11-20T08:00:00Z"));
        let output = serde_json::to_value(&release).unwrap();
        assert_eq!(output["published_at"], "2026-11-20T08:00:00Z");

        // A request written without the field still reads back.
        let mut request = output;
        request.as_object_mut().unwrap().remove("published_at");
        let read: Release = serde_json::from_value(request).unwrap();
        assert!(read.published_at.is_none());
    }

    #[test]
    fn a_release_page_needs_no_package() {
        let payload = json!({"tag_name": "release-2.2.0", "name": "2.2.0", "body": "Notes", "assets": []});
        let release = parse_release_page(&payload, Arch::Arm64).unwrap();
        assert_eq!(release.url, "https://github.com/1003129155/jietuba/releases/tag/release-2.2.0");
        assert_eq!((release.title.as_str(), release.notes.as_str()), ("2.2.0", "Notes"));
        assert!(release.asset_name.is_empty() && release.artifact.urls.is_empty());
        let draft = json!({"tag_name": "release-2.2.0", "draft": true});
        assert_eq!(parse_release_page(&draft, Arch::Arm64).unwrap_err().code, "release");
    }

    #[test]
    fn only_a_mac_package_counts_on_macos() {
        let named = |names: &[&str]| json!({"assets": names.iter().map(|name| json!({"name": name})).collect::<Vec<_>>()});
        let windows = "jietuba_lite-2.3.0-arm64.zip";
        assert!(has_mac_package(&named(&[windows, "jietuba-2.3.0-macos-arm64.dmg"]), "2.3.0"));
        assert!(has_mac_package(&named(&["jietuba-2.3.0-macos-arm64.dmg"]), "release-2.3.0"));
        assert!(!has_mac_package(&named(&[windows]), "2.3.0"));
        assert!(!has_mac_package(&named(&["jietuba-2.2.9-macos-arm64.dmg"]), "2.3.0"));
        assert!(!has_mac_package(&json!({}), "2.3.0"));
    }

    #[test]
    fn missing_lite_package_does_not_fall_back_to_full() {
        let payload = json!({"tag_name": "release-2.2.0", "assets": [{
            "name": "jietuba_pp-release-2.2.0-x64.zip",
            "browser_download_url": "https://example.com/full.zip",
        }]});
        assert_eq!(
            parse_release(&payload, Arch::X64, AppVariant::Lite)
                .unwrap_err()
                .code,
            "asset"
        );
    }
}
fn network(e: reqwest::Error) -> crate::Error {
    crate::Error {
        code: "network",
        message: e.to_string(),
    }
}
pub async fn cancelled(flag: &AtomicBool) {
    loop {
        if flag.load(Ordering::Acquire) {
            return;
        }
        tokio::time::sleep(Duration::from_millis(25)).await;
    }
}
/// 第一次重试前等多久，之后每次等四倍。
#[cfg(not(test))]
const PAUSE: Duration = Duration::from_millis(250);
#[cfg(test)]
const PAUSE: Duration = Duration::from_millis(5);
async fn pause(attempt: u32, flag: &AtomicBool) -> Result<()> {
    tokio::select! {
        _ = tokio::time::sleep(PAUSE * 4u32.pow(attempt)) => Ok(()),
        _ = cancelled(flag) => fail("cancelled", "下载已取消"),
    }
}
/// 取一个小文件，连续失败 `attempts` 次才报错。慢不算失败，与下载包的规则相同。
async fn fetch(client: &reqwest::Client, url: &str, attempts: u32, flag: &AtomicBool) -> Result<Vec<u8>> {
    contract::validate_url(url)?;
    let request = || async {
        let response = client.get(url).send().await?.error_for_status()?;
        response.bytes().await
    };
    let mut attempt = 0;
    loop {
        let error = tokio::select! {
            r = request() => match r {
                Ok(bytes) if bytes.len() > 1024 * 1024 => return fail("release", "Release 响应过大"),
                Ok(bytes) => return Ok(bytes.into()),
                Err(e) => network(e),
            },
            _ = cancelled(flag) => return fail("cancelled", "检查已取消"),
        };
        if attempt + 1 >= attempts {
            return Err(error);
        }
        pause(attempt, flag).await?;
        attempt += 1;
    }
}
/// `variant` picks the package to download; without one only the release page is described. The second
/// value tells whether the release has anything for this system.
pub async fn fetch_latest(arch: Arch, variant: Option<AppVariant>, flag: &AtomicBool) -> Result<(Release, bool)> {
    if let Some(variant) = variant {
        return Ok((latest_from(&HOSTS, manifest::RELEASE_KEYS, arch, variant, flag).await?, true));
    }
    let data: Value = serde_json::from_slice(&fetch(&client()?, HOSTS[0].latest, ATTEMPTS, flag).await?)?;
    let release = parse_release_page(&data, arch)?;
    let offered = has_mac_package(&data, &release.tag_name);
    Ok((release, offered))
}
async fn latest_from(hosts: &[Host<'_>; 2], keys: &str, arch: Arch, variant: AppVariant, flag: &AtomicBool) -> Result<Release> {
    let client = client()?;
    let [origin, mirror] = hosts;
    let page = fetch(&client, origin.latest, ATTEMPTS, flag)
        .await
        .and_then(|bytes| Ok(serde_json::from_slice::<Value>(&bytes)?));
    let error = match page {
        Ok(data) => return parse_release(&data, arch, variant),
        Err(e) if e.code == "cancelled" => return Err(e),
        Err(e) => e,
    };
    // 镜像都不通时报 GitHub 的错误，那才是原因。
    mirrored_release(&client, mirror, keys, arch, variant, flag).await.or(Err(error))
}
/// 镜像的发布页只用来得知版本号，其余都取自签过名的清单。
async fn mirrored_release(client: &reqwest::Client, mirror: &Host<'_>, keys: &str, arch: Arch, variant: AppVariant, flag: &AtomicBool) -> Result<Release> {
    let page: Value = serde_json::from_slice(&fetch(client, mirror.latest, 1, flag).await?)?;
    let tag = page.get("tag_name").and_then(Value::as_str).unwrap_or("");
    contract::version(tag)?;
    let manifest = manifest::open(&fetch(client, &mirror.file(tag, manifest::FILE), 1, flag).await?, keys, tag)?;
    let package = manifest.package(&variant.asset_name(tag, arch))?;
    Ok(Release {
        tag_name: tag.into(),
        title: manifest.title.chars().take(500).collect(),
        notes: manifest.notes.chars().take(12000).collect(),
        url: page_url(tag),
        asset_name: package.name.clone(),
        arch,
        artifact: DownloadArtifact {
            urls: vec![mirror.file(tag, &package.name)],
            size: Some(package.size),
        },
        published_at: Some(manifest.published_at.clone()),
    })
}
/// 按签过名的清单下载发布包。没下完的部分按内容的哈希存在 `store` 里，下次接着下。
pub async fn download_package(release: &Release, store: &Path, destination: &Path, flag: &AtomicBool, progress: impl FnMut(u64, Option<u64>, &str) -> Result<()>) -> Result<()> {
    package_from(&HOSTS, manifest::RELEASE_KEYS, release, store, destination, flag, progress).await
}
async fn package_from(
    hosts: &[Host<'_>],
    keys: &str,
    release: &Release,
    store: &Path,
    destination: &Path,
    flag: &AtomicBool,
    progress: impl FnMut(u64, Option<u64>, &str) -> Result<()>,
) -> Result<()> {
    let tag = &release.tag_name;
    let client = client()?;
    // 从查到新版本的站点开始：是镜像的话，GitHub 在检查时已经连续失败过。
    let mut hosts: Vec<_> = hosts.iter().collect();
    hosts.sort_by_key(|host| !release.artifact.urls.iter().any(|url| url.starts_with(host.files)));
    let mut last_error = None;
    for (i, host) in hosts.iter().enumerate() {
        let opened = fetch(&client, &host.file(tag, manifest::FILE), ATTEMPTS, flag)
            .await
            .and_then(|bytes| manifest::open(&bytes, keys, tag));
        let manifest = match opened {
            Ok(manifest) => manifest,
            Err(e) if e.code == "cancelled" => return Err(e),
            Err(e) => {
                last_error = Some(e);
                continue;
            }
        };
        let package = manifest.package(&release.asset_name)?;
        // 刚才没拿到清单的站点放到最后，不必先等它再失败几次。
        let urls: Vec<_> = hosts[i..].iter().chain(&hosts[..i]).map(|h| h.file(tag, &package.name)).collect();
        let expected = Expected { size: package.size, sha256: &package.sha256 };
        // 用时改名搬走，同时运行的两个更新器不会写同一个文件。
        let partial = destination.with_extension("part");
        let kept = store.join(format!("{}.part", package.sha256));
        let _ = fs::rename(&kept, &partial);
        let result = download_file(&urls, destination, flag, expected, ATTEMPTS, progress).await;
        if result.is_err() {
            let _ = fs::rename(&partial, &kept);
        }
        return result.map(|_| ());
    }
    Err(last_error.unwrap())
}
/// 下载结果应有的大小和 SHA-256。某个源给的内容对不上时不再重试它，直接换下一个源：
/// 镜像返回的错误页、被改动的文件重下一遍还是一样。
#[derive(Clone, Copy)]
pub struct Expected<'a> {
    pub size: u64,
    pub sha256: &'a str,
}
/// 断线前多下了这么多就算有进展，不计入连续失败。
#[cfg(not(test))]
const HEADWAY: u64 = 1024 * 1024;
#[cfg(test)]
const HEADWAY: u64 = 4;
/// 依次试每个地址，各连续失败 `attempts` 次才换下一个。返回下载成功的那个地址。
///
/// 断线后从已有的部分接着下，换了源也一样：最后按 `expected` 核对，不必先确认两个源是同一份文件。
/// 失败或取消时，没下完的部分留在 `destination` 旁的 `.part` 里。
pub async fn download_file(
    urls: &[String],
    destination: &Path,
    flag: &AtomicBool,
    expected: Expected<'_>,
    attempts: u32,
    mut progress: impl FnMut(u64, Option<u64>, &str) -> Result<()>,
) -> Result<String> {
    if urls.is_empty() {
        return fail("source", "没有下载源");
    }
    let client = client()?;
    let partial = destination.with_extension("part");
    let length = || fs::metadata(&partial).map_or(0, |meta| meta.len());
    let mut last_error = crate::Error {
        code: "network",
        message: "下载失败".into(),
    };
    let mut wrong_file_seen = false;
    for url in urls {
        contract::validate_url(url)?;
        let started = Instant::now();
        let mut failures = 0;
        let mut restarted = false;
        loop {
            let kept = length();
            let limit = FILE_LIMIT.saturating_sub(started.elapsed());
            let error = match transfer(&client, url, &partial, limit, flag, expected, &mut progress).await {
                Ok(()) => {
                    crate::platform::durable_rename(&partial, destination)?;
                    return Ok(url.clone());
                }
                Err(e) => e,
            };
            if error.code == "hash" || length() == 0 {
                let _ = fs::remove_file(&partial);
            }
            if error.code == "cancelled" || error.code == "protocol" {
                return Err(error);
            }
            // 接着下的文件对不上，错的可能是以前那部分，从头再下一次才算这个源的。
            let restart = error.code == "hash" && kept > 0 && !restarted;
            let wrong_file = (error.code == "size" || error.code == "hash") && !restart;
            // 有源给了不对的文件时报这个，不被后面的网络错误盖掉。
            if wrong_file || !wrong_file_seen {
                last_error = error;
                wrong_file_seen = wrong_file;
            }
            if wrong_file || started.elapsed() >= FILE_LIMIT {
                break;
            }
            if restart {
                restarted = true;
                continue;
            }
            failures = if length() >= kept + HEADWAY { 1 } else { failures + 1 };
            if failures >= attempts {
                break;
            }
            pause(failures - 1, flag).await?;
        }
    }
    Err(last_error)
}
/// 从 `partial` 的末尾接着下完并核对。响应的内容不对时撤掉这次写入的部分。
async fn transfer(
    client: &reqwest::Client,
    url: &str,
    partial: &Path,
    limit: Duration,
    flag: &AtomicBool,
    expected: Expected<'_>,
    progress: &mut impl FnMut(u64, Option<u64>, &str) -> Result<()>,
) -> Result<()> {
    let mut output = fs::OpenOptions::new().create(true).truncate(false).write(true).open(partial)?;
    let kept = output.seek(SeekFrom::End(0))?;
    if kept < expected.size {
        let received = receive(client, url, &mut output, kept, limit, flag, expected.size, progress).await;
        if received.as_ref().is_err_and(|e| e.code == "size") {
            output.set_len(kept)?;
        }
        received?;
        output.sync_all()?;
    }
    drop(output);
    if crate::hash_file(partial)? != expected.sha256 {
        return fail("hash", "下载源的文件校验失败");
    }
    progress(expected.size, Some(expected.size), url)
}
#[allow(clippy::too_many_arguments)]
async fn receive(
    client: &reqwest::Client,
    url: &str,
    output: &mut fs::File,
    kept: u64,
    limit: Duration,
    flag: &AtomicBool,
    size: u64,
    progress: &mut impl FnMut(u64, Option<u64>, &str) -> Result<()>,
) -> Result<()> {
    const WRONG_SIZE: &str = "下载源的文件大小不符";
    let mut request = client.get(url).timeout(limit);
    if kept > 0 {
        request = request.header(RANGE, format!("bytes={kept}-"));
    }
    let mut response = tokio::select! {
        r = request.send() => r.map_err(network)?.error_for_status().map_err(network)?,
        _ = cancelled(flag) => return fail("cancelled", "下载已取消"),
    };
    // 不支持续传的源回 200，从头发整个文件，已有的部分收下但不写。
    let mut received = if response.status() == StatusCode::PARTIAL_CONTENT { kept } else { 0 };
    if response.content_length().is_some_and(|n| received + n != size) {
        return fail("size", WRONG_SIZE);
    }
    progress(received, Some(size), url)?;
    let mut last = Instant::now();
    loop {
        let chunk = tokio::select! {
            r = response.chunk() => r.map_err(network)?,
            _ = cancelled(flag) => return fail("cancelled", "下载已取消"),
        };
        let Some(chunk) = chunk else { break };
        let skip = kept.saturating_sub(received).min(chunk.len() as u64);
        received += chunk.len() as u64;
        // 没声明长度的响应开始前没法比大小，超出清单就不必收完。
        if received > size {
            return fail("size", WRONG_SIZE);
        }
        output.write_all(&chunk[skip as usize..])?;
        if last.elapsed() >= Duration::from_millis(100) {
            progress(received, Some(size), url)?;
            last = Instant::now();
        }
    }
    if received != size {
        return fail("size", WRONG_SIZE);
    }
    Ok(())
}

/// 本机假下载源：每个路径回一种固定响应，并记下各路径被请求的次数。
#[cfg(test)]
pub(crate) mod fake_source {
    use std::{
        collections::HashMap,
        io::{Read, Write},
        net::TcpListener,
        sync::{Arc, Mutex},
        thread,
        time::Duration,
    };

    #[derive(Clone)]
    pub enum Reply {
        /// 200，如实声明长度。
        Body(Vec<u8>),
        /// 200，声明 `declared` 字节，只发出 `sent` 就不再发送。
        Stall { declared: usize, sent: Vec<u8> },
        /// 200，分块传输不声明长度，发出 `sent` 后不再发送也不结束。
        Unsized(Vec<u8>),
        /// 不声明长度，正常发完。
        Page(Vec<u8>),
        /// 200，每 400 毫秒发一个字节。
        Drip(Vec<u8>),
        /// 200，分 10 份发，每份等 600 毫秒。
        Slow(Vec<u8>),
        /// 前几次请求回 503，之后正常。
        FailFirst(usize, Vec<u8>),
        /// 支持续传，每次发出这么多字节就断开。其余几种都不支持，总是从头发。
        Ranged(Vec<u8>, usize),
    }

    pub struct Source {
        base: String,
        hits: Arc<Mutex<HashMap<String, usize>>>,
        ranges: Arc<Mutex<Vec<(String, String)>>>,
    }

    impl Source {
        /// 没登记的路径回 404。
        pub fn start(routes: Vec<(&str, Reply)>) -> Self {
            let listener = TcpListener::bind("127.0.0.1:0").unwrap();
            let base = format!("http://{}", listener.local_addr().unwrap());
            let routes: Arc<HashMap<String, Reply>> = Arc::new(routes.into_iter().map(|(p, r)| (p.to_string(), r)).collect());
            let hits = Arc::new(Mutex::new(HashMap::new()));
            let counter = hits.clone();
            let ranges = Arc::new(Mutex::new(Vec::new()));
            let seen = ranges.clone();
            thread::spawn(move || {
                for stream in listener.incoming() {
                    let Ok(mut stream) = stream else { continue };
                    let (routes, counter, seen) = (routes.clone(), counter.clone(), seen.clone());
                    thread::spawn(move || {
                        let mut request = Vec::new();
                        let mut buf = [0u8; 1024];
                        while !request.windows(4).any(|w| w == b"\r\n\r\n") {
                            match stream.read(&mut buf) {
                                Ok(0) | Err(_) => return,
                                Ok(n) => request.extend_from_slice(&buf[..n]),
                            }
                        }
                        let path = String::from_utf8_lossy(&request).split_whitespace().nth(1).unwrap_or("").to_string();
                        let hit = {
                            let mut counter = counter.lock().unwrap();
                            let hits = counter.entry(path.clone()).or_default();
                            *hits += 1;
                            *hits
                        };
                        let text = String::from_utf8_lossy(&request).to_lowercase();
                        let range = text.lines().find_map(|line| line.strip_prefix("range: ")).unwrap_or("").to_string();
                        seen.lock().unwrap().push((path.clone(), range.clone()));
                        let head = |len: usize| format!("HTTP/1.1 200 OK\r\nContent-Length: {len}\r\nConnection: close\r\n\r\n");
                        let _ = match routes.get(&path).cloned() {
                            Some(Reply::Body(body)) => stream.write_all(head(body.len()).as_bytes()).and_then(|_| stream.write_all(&body)),
                            Some(Reply::Stall { declared, sent }) => {
                                let sent = stream.write_all(head(declared).as_bytes()).and_then(|_| stream.write_all(&sent)).and_then(|_| stream.flush());
                                thread::sleep(super::STALL * 2);
                                sent
                            }
                            Some(Reply::Unsized(sent)) => {
                                let head = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
                                let chunk = format!("{:x}\r\n", sent.len());
                                let sent = [head.as_bytes(), chunk.as_bytes(), &sent, b"\r\n"].iter().try_for_each(|part| stream.write_all(part)).and_then(|_| stream.flush());
                                thread::sleep(super::STALL * 2);
                                sent
                            }
                            Some(Reply::Page(body)) => {
                                let head = format!("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n{:x}\r\n", body.len());
                                [head.as_bytes(), &body, b"\r\n0\r\n\r\n"].iter().try_for_each(|part| stream.write_all(part))
                            }
                            Some(Reply::Drip(body)) => stream.write_all(head(body.len()).as_bytes()).and_then(|_| {
                                body.iter().try_for_each(|byte| {
                                    thread::sleep(Duration::from_millis(400));
                                    stream.write_all(&[*byte])
                                })
                            }),
                            Some(Reply::Slow(body)) => stream.write_all(head(body.len()).as_bytes()).and_then(|_| {
                                body.chunks(body.len().div_ceil(10)).try_for_each(|part| {
                                    thread::sleep(Duration::from_millis(600));
                                    stream.write_all(part)
                                })
                            }),
                            Some(Reply::Ranged(body, each)) => {
                                let from: usize = range.strip_prefix("bytes=").map_or(0, |r| r.trim_end_matches('-').parse().unwrap());
                                let head = match from {
                                    0 => head(body.len()),
                                    _ => format!("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {from}-{}/{}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", body.len() - 1, body.len(), body.len() - from),
                                };
                                let end = body.len().min(from.saturating_add(each));
                                stream.write_all(head.as_bytes()).and_then(|_| stream.write_all(&body[from..end]))
                            }
                            Some(Reply::FailFirst(failures, _)) if hit <= failures => {
                                stream.write_all(b"HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                            }
                            Some(Reply::FailFirst(_, body)) => stream.write_all(head(body.len()).as_bytes()).and_then(|_| stream.write_all(&body)),
                            None => stream.write_all(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"),
                        };
                    });
                }
            });
            Self { base, hits, ranges }
        }

        pub fn url(&self, path: &str) -> String {
            format!("{}{path}", self.base)
        }

        /// 这个路径历次请求的 Range 头，没带的为空。
        pub fn ranges(&self, path: &str) -> Vec<String> {
            self.ranges.lock().unwrap().iter().filter(|(p, _)| p == path).map(|(_, range)| range.clone()).collect()
        }

        pub fn hits(&self, path: &str) -> usize {
            self.hits.lock().unwrap().get(path).copied().unwrap_or(0)
        }
    }

    pub fn sha256(data: &[u8]) -> String {
        use sha2::{Digest, Sha256};
        hex::encode(Sha256::digest(data))
    }

    pub fn block_on<F: std::future::Future>(future: F) -> F::Output {
        tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap().block_on(future)
    }
}

#[cfg(test)]
mod source_fallback_tests {
    use super::fake_source::{block_on, sha256, Reply, Source};
    use super::{download_file, Expected, FILE_LIMIT};
    use std::{
        fs,
        path::{Path, PathBuf},
        sync::atomic::AtomicBool,
    };

    const MODEL: &[u8] = b"model bytes v1";

    pub(super) fn temp_dir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("updater-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn fetch(source: &Source, paths: &[&str], expected: Expected<'_>, dir: &Path) -> crate::Result<()> {
        let urls: Vec<_> = paths.iter().map(|p| source.url(p)).collect();
        block_on(download_file(&urls, &dir.join("file.bin"), &AtomicBool::new(false), expected, 2, |_, _, _| Ok(()))).map(|_| ())
    }

    #[test]
    fn a_source_with_the_wrong_file_is_left_for_the_next_one() {
        let dir = temp_dir("fallback");
        let source = Source::start(vec![
            ("/tampered", Reply::Body(b"model bytes v2".to_vec())),
            ("/error-page", Reply::Body(b"<html>busy</html>".to_vec())),
            ("/stalled", Reply::Stall { declared: MODEL.len(), sent: MODEL[..4].to_vec() }),
            ("/good", Reply::Body(MODEL.to_vec())),
        ]);
        let hash = sha256(MODEL);
        let expected = Expected { size: MODEL.len() as u64, sha256: &hash };
        fetch(&source, &["/tampered", "/error-page", "/stalled", "/good"], expected, &dir).unwrap();
        assert_eq!(fs::read(dir.join("file.bin")).unwrap(), MODEL);
        assert!(!dir.join("file.part").exists());
        // 内容不对的源不重试；卡住的源和网络错误一样再试一次。
        let hits = ["/tampered", "/error-page", "/stalled", "/good"].map(|p| source.hits(p));
        assert_eq!(hits, [1, 1, 2, 1]);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn when_no_source_has_the_right_file_the_hash_failure_is_reported() {
        let dir = temp_dir("all-wrong");
        let source = Source::start(vec![
            ("/error-page", Reply::Body(b"<html>busy</html>".to_vec())),
            ("/tampered", Reply::Body(b"model bytes v2".to_vec())),
        ]);
        let hash = sha256(MODEL);
        let expected = Expected { size: MODEL.len() as u64, sha256: &hash };
        let error = fetch(&source, &["/error-page", "/tampered"], expected, &dir).unwrap_err();
        assert_eq!(error.code, "hash");
        assert!(!dir.join("file.bin").exists() && !dir.join("file.part").exists());
        assert_eq!([source.hits("/error-page"), source.hits("/tampered")], [1, 1]);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_source_without_a_length_stops_as_soon_as_it_sends_too_much() {
        let dir = temp_dir("oversized");
        let source = Source::start(vec![
            ("/oversized", Reply::Unsized(b"a much longer page than the model".to_vec())),
            ("/good", Reply::Body(MODEL.to_vec())),
        ]);
        let hash = sha256(MODEL);
        let expected = Expected { size: MODEL.len() as u64, sha256: &hash };
        fetch(&source, &["/oversized", "/good"], expected, &dir).unwrap();
        assert_eq!(fs::read(dir.join("file.bin")).unwrap(), MODEL);
        // 没等到超时就按内容不对换源，所以只请求一次。
        assert_eq!([source.hits("/oversized"), source.hits("/good")], [1, 1]);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_source_too_slow_for_the_file_is_not_tried_again() {
        let dir = temp_dir("slow");
        let content = [b'x'; 60];
        let source = Source::start(vec![("/slow", Reply::Drip(content.to_vec())), ("/good", Reply::Body(content.to_vec()))]);
        let hash = sha256(&content);
        let expected = Expected { size: content.len() as u64, sha256: &hash };
        let started = std::time::Instant::now();
        fetch(&source, &["/slow", "/good"], expected, &dir).unwrap();
        assert!(started.elapsed() >= FILE_LIMIT);
        assert_eq!([source.hits("/slow"), source.hits("/good")], [1, 1]);
        let _ = fs::remove_dir_all(&dir);
    }
}

#[cfg(test)]
mod resume_tests {
    use super::fake_source::{block_on, sha256, Reply, Source};
    use super::source_fallback_tests::temp_dir;
    use super::*;
    use std::path::PathBuf;

    const CONTENT: &[u8] = b"0123456789abcdefghijklmnopqrstuvwxyz";

    struct Attempt {
        dir: PathBuf,
        attempts: u32,
        /// 收到这么多字节时取消。
        cancel_at: u64,
    }
    impl Attempt {
        fn new(name: &str) -> Self {
            Self { dir: temp_dir(&format!("resume-{name}")), attempts: 2, cancel_at: u64::MAX }
        }
        fn kept(self, kept: &[u8]) -> Self {
            fs::write(self.part(), kept).unwrap();
            self
        }
        fn attempts(mut self, attempts: u32) -> Self {
            self.attempts = attempts;
            self
        }
        fn part(&self) -> PathBuf {
            self.dir.join("file.part")
        }
        /// 返回历次报告的进度。
        fn run(&self, source: &Source, paths: &[&str]) -> Result<Vec<u64>> {
            let urls: Vec<_> = paths.iter().map(|path| source.url(path)).collect();
            let hash = sha256(CONTENT);
            let expected = Expected { size: CONTENT.len() as u64, sha256: &hash };
            let flag = AtomicBool::new(false);
            let mut seen = Vec::new();
            let target = self.dir.join("file.bin");
            let result = block_on(download_file(&urls, &target, &flag, expected, self.attempts, |received, _, _| {
                seen.push(received);
                if received >= self.cancel_at {
                    flag.store(true, Ordering::Release);
                }
                Ok(())
            }));
            if result.is_ok() {
                assert_eq!(fs::read(&target).unwrap(), CONTENT);
                assert!(!self.part().exists());
            }
            result.map(|_| seen)
        }
    }
    impl Drop for Attempt {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.dir);
        }
    }

    #[test]
    fn a_source_that_keeps_dropping_is_followed_as_long_as_it_gets_ahead() {
        let source = Source::start(vec![("/a", Reply::Ranged(CONTENT.to_vec(), 10)), ("/b", Reply::Body(CONTENT.to_vec()))]);
        let seen = Attempt::new("dropping").run(&source, &["/a", "/b"]).unwrap();
        assert_eq!(source.ranges("/a"), ["", "bytes=10-", "bytes=20-", "bytes=30-"]);
        assert_eq!(source.hits("/b"), 0);
        assert!(seen.is_sorted(), "{seen:?}");
    }

    #[test]
    fn the_next_source_goes_on_where_the_last_one_gave_up() {
        let source = Source::start(vec![("/a", Reply::Ranged(CONTENT.to_vec(), 1)), ("/b", Reply::Ranged(CONTENT.to_vec(), usize::MAX))]);
        Attempt::new("next-source").attempts(3).run(&source, &["/a", "/b"]).unwrap();
        assert_eq!(source.ranges("/a"), ["", "bytes=1-", "bytes=2-"]);
        assert_eq!(source.ranges("/b"), ["bytes=3-"]);
    }

    #[test]
    fn a_source_that_cannot_resume_sends_everything_again() {
        let source = Source::start(vec![("/a", Reply::Body(CONTENT.to_vec()))]);
        let seen = Attempt::new("whole").kept(b"0123456789").run(&source, &["/a"]).unwrap();
        assert_eq!(source.ranges("/a"), ["bytes=10-"]);
        // 进度跟着重新接收的字节走，不停在原处。
        assert_eq!((seen[0], *seen.last().unwrap()), (0, CONTENT.len() as u64));
    }

    #[test]
    fn a_wrong_page_does_not_spoil_what_was_kept() {
        let source = Source::start(vec![
            ("/page", Reply::Body(b"<html>busy</html>".to_vec())),
            ("/short", Reply::Page(vec![b'x'; CONTENT.len() - 1])),
            ("/endless", Reply::Unsized(vec![b'x'; CONTENT.len() + 1])),
            ("/good", Reply::Ranged(CONTENT.to_vec(), usize::MAX)),
        ]);
        Attempt::new("page").kept(b"0123456789").run(&source, &["/page", "/short", "/endless", "/good"]).unwrap();
        assert_eq!(source.ranges("/good"), ["bytes=10-"]);
    }

    #[test]
    fn what_was_kept_is_dropped_when_the_whole_does_not_match() {
        let source = Source::start(vec![("/good", Reply::Ranged(CONTENT.to_vec(), usize::MAX)), ("/bad", Reply::Ranged(vec![b'x'; CONTENT.len()], usize::MAX))]);
        for (name, kept) in [("damaged", &b"01234x6789"[..]), ("complete", &[b'y'; CONTENT.len()]), ("too-long", &[b'y'; CONTENT.len() + 5])] {
            Attempt::new(name).kept(kept).attempts(1).run(&source, &["/good"]).unwrap_or_else(|e| panic!("{name}: {e}"));
        }
        assert_eq!(source.ranges("/good"), ["bytes=10-", "", "", ""]);
        // 从头下的还是不对，就是这个源的问题，不再试。
        let attempt = Attempt::new("bad").kept(b"0123456789").attempts(5);
        assert_eq!(attempt.run(&source, &["/bad"]).unwrap_err().code, "hash");
        assert_eq!(source.ranges("/bad"), ["bytes=10-", ""]);
        assert!(!attempt.part().exists());
    }

    #[test]
    fn a_cancelled_download_keeps_what_arrived() {
        let source = Source::start(vec![("/a", Reply::Drip(CONTENT.to_vec()))]);
        let mut attempt = Attempt::new("cancelled");
        attempt.cancel_at = 2;
        assert_eq!(attempt.run(&source, &["/a"]).unwrap_err().code, "cancelled");
        let kept = fs::read(attempt.part()).unwrap();
        assert!(kept.len() >= 2 && CONTENT.starts_with(&kept));
    }
}

#[cfg(test)]
mod release_host_tests {
    use super::fake_source::{block_on, sha256, Reply, Source};
    use super::source_fallback_tests::temp_dir;
    use super::*;
    use crate::manifest::test_signing::{public_key, sign};
    use serde_json::json;

    const TAG: &str = "release-2.3.0";
    const PACKAGE: &str = "jietuba_lite-release-2.3.0-x64.zip";
    const CONTENT: &[u8] = b"the real package";

    fn signed(tag: &str, seed: u8) -> Vec<u8> {
        let payload = json!({
            "tag_name": tag, "title": "2.3.0", "notes": "签过名的说明", "published_at": "2027-01-02T03:04:05Z",
            "packages": [{"name": PACKAGE, "size": CONTENT.len(), "sha256": sha256(CONTENT)}],
        });
        sign(&payload.to_string(), seed)
    }
    fn github_page() -> Vec<u8> {
        json!({"tag_name": TAG, "name": "2.3.0", "body": "GitHub 上的说明", "published_at": "2027-01-02T03:04:06Z",
            "assets": [{"name": PACKAGE, "browser_download_url": "https://example.com/lite.zip", "size": CONTENT.len()}]})
        .to_string()
        .into_bytes()
    }
    fn github_release() -> Release {
        parse_release(&serde_json::from_slice(&github_page()).unwrap(), Arch::X64, AppVariant::Lite).unwrap()
    }
    /// 镜像的说明不是原文，时间是同步的时间。
    fn mirror_page() -> Vec<u8> {
        json!({"tag_name": TAG, "name": TAG, "body": "社区镜像", "created_at": "2027-01-05T00:00:00+08:00"}).to_string().into_bytes()
    }

    struct Hosts {
        source: Source,
        urls: [String; 4],
    }
    impl Hosts {
        /// 路径以 `/github` 或 `/gitee` 开头，后接 `/latest`、`/manifest` 或 `/package`。
        fn start(routes: Vec<(&str, Reply)>) -> Self {
            let routes: Vec<_> = routes.into_iter().map(|(path, reply)| (Self::path(path), reply)).collect();
            let source = Source::start(routes.iter().map(|(path, reply)| (path.as_str(), reply.clone())).collect());
            let urls = ["/github/latest", "/github", "/gitee/latest", "/gitee"].map(|path| source.url(path));
            Self { source, urls }
        }
        fn path(name: &str) -> String {
            name.replace("/manifest", &format!("/{TAG}/{}", manifest::FILE)).replace("/package", &format!("/{TAG}/{PACKAGE}"))
        }
        fn hosts(&self) -> [Host<'_>; 2] {
            let [a, b, c, d] = &self.urls;
            [Host { latest: a, files: b }, Host { latest: c, files: d }]
        }
        fn latest(&self) -> Result<Release> {
            block_on(latest_from(&self.hosts(), &public_key(1), Arch::X64, AppVariant::Lite, &AtomicBool::new(false)))
        }
        fn package(&self, name: &str) -> Result<Vec<u8>> {
            self.package_of(&github_release(), name)
        }
        fn package_of(&self, release: &Release, name: &str) -> Result<Vec<u8>> {
            let store = temp_dir(name);
            let result = self.package_in(release, &store);
            // 内容不对或一个字节都没下到时，不留任何东西。
            assert_eq!(fs::read_dir(&store).unwrap().count(), 0);
            let _ = fs::remove_dir_all(&store);
            result
        }
        fn package_in(&self, release: &Release, store: &Path) -> Result<Vec<u8>> {
            let dir = store.join("stage");
            fs::create_dir(&dir).unwrap();
            let target = dir.join("package.zip");
            let result = block_on(package_from(&self.hosts(), &public_key(1), release, store, &target, &AtomicBool::new(false), |_, _, _| Ok(())));
            let content = fs::read(&target);
            assert_eq!(result.is_ok(), content.is_ok());
            assert_eq!(fs::read_dir(&dir).unwrap().count(), usize::from(result.is_ok()));
            let _ = fs::remove_dir_all(&dir);
            result.map(|_| content.unwrap())
        }
        fn hits<const N: usize>(&self, names: [&str; N]) -> [usize; N] {
            names.map(|name| self.source.hits(&Self::path(name)))
        }
    }

    #[test]
    fn the_mirror_is_left_alone_while_github_answers() {
        let hosts = Hosts::start(vec![
            ("/github/latest", Reply::FailFirst(2, github_page())),
            ("/github/manifest", Reply::FailFirst(2, signed(TAG, 1))),
            ("/github/package", Reply::FailFirst(2, CONTENT.to_vec())),
            ("/gitee/latest", Reply::Body(mirror_page())),
            ("/gitee/manifest", Reply::Body(signed(TAG, 1))),
            ("/gitee/package", Reply::Body(CONTENT.to_vec())),
        ]);
        assert_eq!(hosts.latest().unwrap().notes, "GitHub 上的说明");
        assert_eq!(hosts.package("github").unwrap(), CONTENT);
        assert_eq!(hosts.hits(["/github/latest", "/github/manifest", "/github/package"]), [3, 3, 3]);
        assert_eq!(hosts.hits(["/gitee/latest", "/gitee/manifest", "/gitee/package"]), [0, 0, 0]);
    }

    #[test]
    fn a_slow_version_page_is_waited_for() {
        let hosts = Hosts::start(vec![("/github/latest", Reply::Slow(github_page())), ("/gitee/latest", Reply::Body(mirror_page())), ("/gitee/manifest", Reply::Body(signed(TAG, 1)))]);
        assert_eq!(hosts.latest().unwrap().notes, "GitHub 上的说明");
        assert_eq!(hosts.hits(["/github/latest", "/gitee/latest"]), [1, 0]);
    }

    #[test]
    fn a_slow_manifest_is_waited_for() {
        let hosts = Hosts::start(vec![("/github/manifest", Reply::Slow(signed(TAG, 1))), ("/github/package", Reply::Body(CONTENT.to_vec())), ("/gitee/manifest", Reply::Body(signed(TAG, 1)))]);
        assert_eq!(hosts.package("slow-manifest").unwrap(), CONTENT);
        assert_eq!(hosts.hits(["/github/manifest", "/gitee/manifest"]), [1, 0]);
    }

    #[test]
    fn the_mirror_answers_once_github_has_failed_repeatedly() {
        let hosts = Hosts::start(vec![
            ("/gitee/latest", Reply::Body(mirror_page())),
            ("/gitee/manifest", Reply::Body(signed(TAG, 1))),
            ("/gitee/package", Reply::Body(CONTENT.to_vec())),
        ]);
        let release = hosts.latest().unwrap();
        assert_eq!((release.tag_name.as_str(), release.notes.as_str()), (TAG, "签过名的说明"));
        assert_eq!(release.published_at.as_deref(), Some("2027-01-02T03:04:05Z"));
        assert_eq!((release.asset_name.as_str(), release.artifact.size), (PACKAGE, Some(CONTENT.len() as u64)));
        assert_eq!(hosts.package("mirror").unwrap(), CONTENT);
        // 清单已经确认 GitHub 不通，下载包时不再等它。
        assert_eq!(hosts.hits(["/github/latest", "/github/manifest", "/github/package"]), [3, 3, 0]);
    }

    #[test]
    fn a_release_found_on_the_mirror_is_downloaded_from_there_first() {
        let found = |routes: &[(&'static str, Reply)]| {
            let mut routes = routes.to_vec();
            routes.extend([("/gitee/latest", Reply::Body(mirror_page())), ("/gitee/manifest", Reply::Body(signed(TAG, 1)))]);
            let hosts = Hosts::start(routes);
            let release = hosts.latest().unwrap();
            (hosts, release)
        };
        let (hosts, release) = found(&[("/gitee/package", Reply::Body(CONTENT.to_vec()))]);
        assert_eq!(hosts.package_of(&release, "from-mirror").unwrap(), CONTENT);
        assert_eq!(hosts.hits(["/github/manifest", "/github/package", "/gitee/package"]), [0, 0, 1]);

        // 镜像给不出包时仍回到 GitHub。
        let (hosts, release) = found(&[("/github/package", Reply::Body(CONTENT.to_vec()))]);
        assert_eq!(hosts.package_of(&release, "back-to-github").unwrap(), CONTENT);
        assert_eq!(hosts.hits(["/gitee/package", "/github/package"]), [3, 1]);
    }

    #[test]
    fn a_package_github_cannot_deliver_comes_from_the_mirror() {
        let hosts = Hosts::start(vec![("/github/manifest", Reply::Body(signed(TAG, 1))), ("/gitee/package", Reply::Body(CONTENT.to_vec()))]);
        assert_eq!(hosts.package("partial").unwrap(), CONTENT);
        assert_eq!(hosts.hits(["/github/package", "/gitee/package", "/gitee/manifest"]), [3, 1, 0]);
    }

    #[test]
    fn the_next_update_goes_on_with_the_unfinished_package() {
        let store = temp_dir("unfinished");
        let dropping = Hosts::start(vec![("/github/manifest", Reply::Body(signed(TAG, 1))), ("/github/package", Reply::Ranged(CONTENT.to_vec(), 1))]);
        assert_eq!(dropping.package_in(&github_release(), &store).unwrap_err().code, "network");
        let kept = store.join(format!("{}.part", sha256(CONTENT)));
        assert_eq!(fs::read(&kept).unwrap(), &CONTENT[..3]);
        let good = Hosts::start(vec![("/github/manifest", Reply::Body(signed(TAG, 1))), ("/github/package", Reply::Ranged(CONTENT.to_vec(), usize::MAX))]);
        assert_eq!(good.package_in(&github_release(), &store).unwrap(), CONTENT);
        assert_eq!(good.source.ranges(&Hosts::path("/github/package")), ["bytes=3-"]);
        assert_eq!(fs::read_dir(&store).unwrap().count(), 0);
        let _ = fs::remove_dir_all(&store);
    }

    #[test]
    fn whatever_the_mirror_changes_is_refused() {
        let changed = || Reply::Body(b"the fake package".to_vec());
        let package = Hosts::start(vec![("/gitee/manifest", Reply::Body(signed(TAG, 1))), ("/gitee/package", changed())]);
        assert_eq!(package.package("changed").unwrap_err().code, "hash");
        for (name, manifest) in [("other-key", signed(TAG, 2)), ("old-release", signed("release-2.2.9", 1)), ("page", b"<html>".to_vec())] {
            let hosts = Hosts::start(vec![("/gitee/latest", Reply::Body(mirror_page())), ("/gitee/manifest", Reply::Body(manifest)), ("/gitee/package", changed())]);
            assert_eq!(hosts.package(name).unwrap_err().code, "signature", "{name}");
            assert_eq!(hosts.hits(["/gitee/package"]), [0], "{name}");
            // 检查更新时报 GitHub 不通，不把镜像的版本当新版本。
            assert_eq!(hosts.latest().unwrap_err().code, "network", "{name}");
        }
    }

    #[test]
    fn github_packages_are_checked_as_well() {
        let hosts = Hosts::start(vec![("/github/manifest", Reply::Body(signed(TAG, 1))), ("/github/package", Reply::Body(b"the fake package".to_vec()))]);
        assert_eq!(hosts.package("github-changed").unwrap_err().code, "hash");
        assert_eq!(hosts.hits(["/github/package", "/gitee/package"]), [1, 3]);
    }

    #[test]
    fn cancelling_does_not_move_on_to_the_mirror() {
        let hosts = Hosts::start(vec![("/gitee/latest", Reply::Body(mirror_page())), ("/gitee/manifest", Reply::Body(signed(TAG, 1)))]);
        let flag = AtomicBool::new(true);
        let result = block_on(latest_from(&hosts.hosts(), &public_key(1), Arch::X64, AppVariant::Lite, &flag));
        assert_eq!(result.unwrap_err().code, "cancelled");
        assert_eq!(hosts.hits(["/gitee/latest"]), [0]);
    }
}
