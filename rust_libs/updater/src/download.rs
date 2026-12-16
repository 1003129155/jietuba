use crate::{
    contract::{self, AppVariant, Arch, DownloadArtifact, Release},
    fail, Result,
};
use serde_json::Value;
use std::{
    fs,
    io::Write,
    path::Path,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};

pub const LATEST: &str = "https://api.github.com/repos/1003129155/jietuba/releases/latest";
pub fn parse_release(data: &Value, arch: Arch, variant: AppVariant) -> Result<Release> {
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
    let filename = variant.asset_name(tag, arch);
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
        url: format!("https://github.com/1003129155/jietuba/releases/tag/{tag}"),
        asset_name: filename,
        arch,
        artifact: DownloadArtifact {
            urls: vec![url.into()],
            size: matches[0].get("size").and_then(Value::as_u64),
        },
        published_at: data
            .get("published_at")
            .and_then(Value::as_str)
            .map(str::to_owned),
    })
}
/// 连上后这么久收不到数据就断开，换下一次尝试或下一个源。
#[cfg(not(test))]
const STALL: Duration = Duration::from_secs(30);
#[cfg(test)]
const STALL: Duration = Duration::from_millis(500);
pub fn client() -> Result<reqwest::Client> {
    reqwest::Client::builder()
        .user_agent("jietuba-updater")
        .connect_timeout(Duration::from_secs(10))
        .read_timeout(STALL)
        .timeout(Duration::from_secs(900))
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
pub async fn fetch_latest(arch: Arch, variant: AppVariant, flag: &AtomicBool) -> Result<Release> {
    let client = client()?;
    let response = tokio::select! {
        r = client.get(LATEST).header("Accept", "application/vnd.github+json").send() => r.map_err(network)?.error_for_status().map_err(network)?,
        _ = cancelled(flag) => return fail("cancelled", "检查已取消"),
    };
    let bytes = tokio::select! { r = response.bytes() => r.map_err(network)?, _ = cancelled(flag) => return fail("cancelled", "检查已取消") };
    if bytes.len() > 1024 * 1024 {
        return fail("release", "Release 响应过大");
    }
    parse_release(&serde_json::from_slice(&bytes)?, arch, variant)
}
/// 下载结果应有的大小和 SHA-256。某个源给的内容对不上时不再重试它，直接换下一个源：
/// 镜像返回的错误页、被改动的文件重下一遍还是一样。
#[derive(Clone, Copy)]
pub struct Expected<'a> {
    pub size: u64,
    pub sha256: &'a str,
}
/// 返回下载成功的那个地址。
pub async fn download_file(
    artifact: &DownloadArtifact,
    destination: &Path,
    flag: &AtomicBool,
    expected: Option<Expected<'_>>,
    mut progress: impl FnMut(u64, Option<u64>, &str) -> Result<()>,
) -> Result<String> {
    if artifact.urls.is_empty() {
        return fail("source", "没有下载源");
    }
    let client = client()?;
    let partial = destination.with_extension("part");
    let mut last_error = crate::Error {
        code: "network",
        message: "下载失败".into(),
    };
    for url in &artifact.urls {
        contract::validate_url(url)?;
        for attempt in 0..2 {
            let result = async {
                if flag.load(Ordering::Acquire) { return fail("cancelled", "下载已取消"); }
                let mut response = tokio::select! { r = client.get(url).send() => r.map_err(network)?.error_for_status().map_err(network)?, _ = cancelled(flag) => return fail("cancelled", "下载已取消") };
                if let (Some(e), Some(n)) = (expected, response.content_length()) {
                    if n != e.size { return fail("size", "下载源的文件大小不符"); }
                }
                let total = expected.map(|e| e.size).or(response.content_length()).or(artifact.size);
                if total.is_some_and(|n| n > 2 * 1024 * 1024 * 1024) { return fail("size", "下载包过大"); }
                let mut output = fs::OpenOptions::new().write(true).create_new(true).open(&partial)?;
                let mut received = 0; let mut last = Instant::now(); progress(0, total, url)?;
                loop {
                    let chunk = tokio::select! { r = response.chunk() => r.map_err(network)?, _ = cancelled(flag) => return fail("cancelled", "下载已取消") };
                    let Some(chunk) = chunk else { break; };
                    received += chunk.len() as u64;
                    if received > 2 * 1024 * 1024 * 1024 { return fail("size", "下载包过大"); }
                    // 没声明长度的响应开始前没法比大小，超出清单就不必收完。
                    if expected.is_some_and(|e| received > e.size) { return fail("size", "下载源的文件大小不符"); }
                    output.write_all(&chunk)?;
                    if last.elapsed() >= Duration::from_millis(100) { progress(received, total, url)?; last = Instant::now(); }
                }
                output.sync_all()?; drop(output);
                if let Some(e) = expected {
                    if received != e.size { return fail("size", "下载源的文件大小不符"); }
                    if crate::hash_file(&partial)? != e.sha256 { return fail("hash", "下载源的文件校验失败"); }
                }
                if total.is_some_and(|n| n != received) { return fail("network", "下载内容不完整"); }
                progress(received, total, url)?;
                crate::platform::durable_rename(&partial, destination)
            }.await;
            match result {
                Ok(()) => return Ok(url.clone()),
                Err(e) => {
                    let _ = fs::remove_file(&partial);
                    if e.code == "cancelled" || e.code == "protocol" {
                        return Err(e);
                    }
                    let wrong_content = e.code == "size" || e.code == "hash";
                    last_error = e;
                    if wrong_content {
                        break;
                    }
                }
            }
            if attempt == 0 {
                tokio::select! { _ = tokio::time::sleep(Duration::from_millis(250)) => {}, _ = cancelled(flag) => return fail("cancelled", "下载已取消") };
            }
        }
    }
    Err(last_error)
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
    }

    pub struct Source {
        base: String,
        hits: Arc<Mutex<HashMap<String, usize>>>,
    }

    impl Source {
        /// 没登记的路径回 404。
        pub fn start(routes: Vec<(&str, Reply)>) -> Self {
            let listener = TcpListener::bind("127.0.0.1:0").unwrap();
            let base = format!("http://{}", listener.local_addr().unwrap());
            let routes: Arc<HashMap<String, Reply>> = Arc::new(routes.into_iter().map(|(p, r)| (p.to_string(), r)).collect());
            let hits = Arc::new(Mutex::new(HashMap::new()));
            let counter = hits.clone();
            thread::spawn(move || {
                for stream in listener.incoming() {
                    let Ok(mut stream) = stream else { continue };
                    let (routes, counter) = (routes.clone(), counter.clone());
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
                        *counter.lock().unwrap().entry(path.clone()).or_default() += 1;
                        let head = |len: usize| format!("HTTP/1.1 200 OK\r\nContent-Length: {len}\r\nConnection: close\r\n\r\n");
                        let _ = match routes.get(&path).cloned() {
                            Some(Reply::Body(body)) => stream.write_all(head(body.len()).as_bytes()).and_then(|_| stream.write_all(&body)),
                            Some(Reply::Stall { declared, sent }) => {
                                let sent = stream.write_all(head(declared).as_bytes()).and_then(|_| stream.write_all(&sent)).and_then(|_| stream.flush());
                                thread::sleep(Duration::from_secs(3));
                                sent
                            }
                            Some(Reply::Unsized(sent)) => {
                                let head = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
                                let chunk = format!("{:x}\r\n", sent.len());
                                let sent = [head.as_bytes(), chunk.as_bytes(), &sent, b"\r\n"].iter().try_for_each(|part| stream.write_all(part)).and_then(|_| stream.flush());
                                thread::sleep(Duration::from_secs(3));
                                sent
                            }
                            None => stream.write_all(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"),
                        };
                    });
                }
            });
            Self { base, hits }
        }

        pub fn url(&self, path: &str) -> String {
            format!("{}{path}", self.base)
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
    use super::{download_file, Expected};
    use crate::contract::DownloadArtifact;
    use std::{
        fs,
        path::{Path, PathBuf},
        sync::atomic::AtomicBool,
    };

    const MODEL: &[u8] = b"model bytes v1";

    fn temp_dir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("updater-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn fetch(source: &Source, paths: &[&str], expected: Option<Expected<'_>>, dir: &Path) -> crate::Result<()> {
        let artifact = DownloadArtifact { urls: paths.iter().map(|p| source.url(p)).collect(), size: expected.map(|e| e.size) };
        block_on(download_file(&artifact, &dir.join("file.bin"), &AtomicBool::new(false), expected, |_, _, _| Ok(()))).map(|_| ())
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
        fetch(&source, &["/tampered", "/error-page", "/stalled", "/good"], Some(expected), &dir).unwrap();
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
        let error = fetch(&source, &["/error-page", "/tampered"], Some(expected), &dir).unwrap_err();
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
        fetch(&source, &["/oversized", "/good"], Some(expected), &dir).unwrap();
        assert_eq!(fs::read(dir.join("file.bin")).unwrap(), MODEL);
        // 没等到超时就按内容不对换源，所以只请求一次。
        assert_eq!([source.hits("/oversized"), source.hits("/good")], [1, 1]);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn http_errors_are_retried_once_and_unchecked_downloads_keep_what_was_sent() {
        let dir = temp_dir("retry");
        let source = Source::start(vec![("/package.zip", Reply::Body(b"any bytes".to_vec()))]);
        fetch(&source, &["/missing", "/package.zip"], None, &dir).unwrap();
        assert_eq!(fs::read(dir.join("file.bin")).unwrap(), b"any bytes");
        assert_eq!([source.hits("/missing"), source.hits("/package.zip")], [2, 1]);
        let _ = fs::remove_dir_all(&dir);
    }
}
