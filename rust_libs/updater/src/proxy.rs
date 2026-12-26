//! Windows 的系统代理：固定代理或 PAC 脚本。reqwest 自己只认环境变量。
use reqwest::{Proxy, Url};

struct Settings {
    /// `host:port`，或 `http=…;https=…` 这样按协议分开写。
    server: String,
    /// 不走代理的主机，分号隔开，可带 `*`。
    bypass: String,
    /// PAC 脚本地址。
    script: String,
}

/// 没有设置系统代理时返回 None，沿用环境变量。
pub fn system() -> Option<Proxy> {
    let settings = windows::settings()?;
    if settings.server.is_empty() && settings.script.is_empty() {
        return None;
    }
    Some(settings.into_proxy())
}

impl Settings {
    fn into_proxy(self) -> Proxy {
        Proxy::custom(move |url| self.address(url))
    }
    /// 访问 `url` 用的代理地址，None 是直连。脚本取不到或执行失败时用固定代理。
    fn address(&self, url: &Url) -> Option<String> {
        let host = url.host_str()?.to_ascii_lowercase();
        if host == "localhost" || host.starts_with("127.") || host == "[::1]" {
            return None;
        }
        if !self.script.is_empty() {
            if let Some(server) = windows::run_script(&self.script, url) {
                return server_for(&server, url.scheme());
            }
        }
        let bypass = self.bypass.to_ascii_lowercase();
        if bypass.split([';', ' ']).any(|rule| matches(rule.trim(), &host)) {
            return None;
        }
        server_for(&self.server, url.scheme())
    }
}

fn server_for(servers: &str, scheme: &str) -> Option<String> {
    let server = servers.split([';', ' ']).find_map(|entry| match entry.split_once('=') {
        Some((name, server)) => (name.trim().eq_ignore_ascii_case(scheme)).then_some(server.trim()),
        None => Some(entry.trim()).filter(|server| !server.is_empty()),
    })?;
    match server.split_once("://") {
        None => Some(format!("http://{server}")),
        Some(("http" | "https", _)) => Some(server.to_owned()),
        // 没有编入 SOCKS 支持。
        Some(_) => None,
    }
}

fn matches(rule: &str, host: &str) -> bool {
    match rule.split_once('*') {
        None => rule == host,
        Some((head, tail)) => host.strip_prefix(head).is_some_and(|rest| {
            rest.char_indices().map(|(i, _)| i).chain([rest.len()]).any(|i| matches(tail, &rest[i..]))
        }),
    }
}

#[cfg(windows)]
mod windows {
    use super::{Settings, Url};
    use std::ptr::{null, null_mut};
    use windows_sys::Win32::{Foundation::GlobalFree, Networking::WinHttp::*};

    /// 取走 WinHTTP 分配的字符串。
    unsafe fn take(text: *mut u16) -> String {
        if text.is_null() {
            return String::new();
        }
        let length = (0..).take_while(|&i| *text.add(i) != 0).count();
        let value = String::from_utf16_lossy(std::slice::from_raw_parts(text, length));
        GlobalFree(text.cast());
        value
    }

    pub fn settings() -> Option<Settings> {
        unsafe {
            let mut config: WINHTTP_CURRENT_USER_IE_PROXY_CONFIG = std::mem::zeroed();
            if WinHttpGetIEProxyConfigForCurrentUser(&mut config) == 0 {
                return None;
            }
            Some(Settings {
                server: take(config.lpszProxy),
                bypass: take(config.lpszProxyBypass),
                script: take(config.lpszAutoConfigUrl),
            })
        }
    }

    /// 脚本给出的代理，直连时为空；取不到脚本或执行失败时返回 None。
    pub fn run_script(script: &str, url: &Url) -> Option<String> {
        let wide = |text: &str| text.encode_utf16().chain([0]).collect::<Vec<_>>();
        let (script, url) = (wide(script), wide(url.as_str()));
        unsafe {
            let session = WinHttpOpen(null(), WINHTTP_ACCESS_TYPE_NO_PROXY, null(), null(), 0);
            if session.is_null() {
                return None;
            }
            WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
            let mut options: WINHTTP_AUTOPROXY_OPTIONS = std::mem::zeroed();
            options.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
            options.lpszAutoConfigUrl = script.as_ptr();
            options.fAutoLogonIfChallenged = 1;
            let mut info = WINHTTP_PROXY_INFO { dwAccessType: 0, lpszProxy: null_mut(), lpszProxyBypass: null_mut() };
            let found = WinHttpGetProxyForUrl(session, url.as_ptr(), &mut options, &mut info) != 0;
            WinHttpCloseHandle(session);
            let server = take(info.lpszProxy);
            take(info.lpszProxyBypass);
            found.then_some(server)
        }
    }
}
#[cfg(not(windows))]
mod windows {
    pub fn settings() -> Option<super::Settings> {
        None
    }
    pub fn run_script(_: &str, _: &super::Url) -> Option<String> {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        io::{BufRead, BufReader, Write},
        net::TcpListener,
        sync::mpsc,
    };

    fn address(server: &str, bypass: &str, url: &str) -> Option<String> {
        let settings = Settings { server: server.into(), bypass: bypass.into(), script: String::new() };
        settings.address(&url.parse().unwrap())
    }

    #[test]
    fn a_fixed_proxy_serves_every_host_outside_its_exceptions() {
        let proxy = Some("http://127.0.0.1:7890".to_owned());
        assert_eq!(address("127.0.0.1:7890", "", "https://github.com/a"), proxy);
        assert_eq!(address("http://127.0.0.1:7890", "", "https://github.com/a"), proxy);
        let bypass = "localhost;127.*;192.168.*;*.GITEE.com;<local>";
        assert_eq!(address("127.0.0.1:7890", bypass, "https://github.com/a"), proxy);
        assert_eq!(address("127.0.0.1:7890", bypass, "https://foo.gitee.com/a"), None);
        assert_eq!(address("127.0.0.1:7890", "*", "https://github.com/a"), None);
        assert_eq!(address("127.0.0.1:7890", "", "http://127.0.0.1:80/a"), None);
    }

    #[test]
    fn a_proxy_given_per_protocol_is_taken_for_its_own_protocol() {
        let servers = "http=127.0.0.1:1;https=127.0.0.1:2;socks=127.0.0.1:3";
        assert_eq!(address(servers, "", "https://github.com").as_deref(), Some("http://127.0.0.1:2"));
        assert_eq!(address("socks=127.0.0.1:3", "", "https://github.com"), None);
        assert_eq!(address("socks5://127.0.0.1:3", "", "https://github.com"), None);
    }

    /// 对每个连接都回同一段内容，并报告请求的第一行。
    fn serve(kind: &'static str, body: String) -> (u16, mpsc::Receiver<String>) {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let (send, receive) = mpsc::channel();
        std::thread::spawn(move || {
            for stream in listener.incoming() {
                let mut stream = stream.unwrap();
                let mut lines = BufReader::new(stream.try_clone().unwrap()).lines().map_while(|line| line.ok());
                let Some(first) = lines.next() else { continue };
                while lines.next().is_some_and(|line| !line.is_empty()) {}
                let _ = send.send(first);
                let _ = write!(stream, "HTTP/1.1 200 OK\r\nContent-Type: {kind}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}", body.len());
            }
        });
        (port, receive)
    }

    fn get(settings: Settings, url: &str) -> reqwest::Result<String> {
        let client = reqwest::Client::builder().proxy(settings.into_proxy()).build()?;
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
        runtime.block_on(async { client.get(url).send().await?.text().await })
    }

    #[test]
    fn requests_go_through_the_fixed_proxy() {
        let (port, requests) = serve("text/plain", "from the proxy".into());
        let settings = Settings { server: format!("127.0.0.1:{port}"), bypass: String::new(), script: String::new() };
        assert_eq!(get(settings, "http://release.invalid/a").unwrap(), "from the proxy");
        assert_eq!(requests.recv().unwrap(), "GET http://release.invalid/a HTTP/1.1");
    }

    #[cfg(windows)]
    #[test]
    fn a_script_picks_the_proxy_for_each_host() {
        let (proxy, _requests) = serve("text/plain", "from the proxy".into());
        let script = format!("function FindProxyForURL(url, host) {{ return host == 'direct.invalid' ? 'DIRECT' : 'PROXY 127.0.0.1:{proxy}'; }}");
        let (port, _scripts) = serve("application/x-ns-proxy-autoconfig", script);
        let settings = |script: String| Settings { server: "127.0.0.1:9".into(), bypass: String::new(), script };
        let script = format!("http://127.0.0.1:{port}/proxy.pac");
        assert_eq!(settings(script.clone()).address(&"https://direct.invalid/".parse().unwrap()), None);
        assert_eq!(get(settings(script), "http://release.invalid/a").unwrap(), "from the proxy");
        // 脚本取不到时用固定代理。
        let missing = settings("http://127.0.0.1:9/none.pac".into());
        assert_eq!(missing.address(&"https://github.com/".parse().unwrap()).as_deref(), Some("http://127.0.0.1:9"));
    }
}
