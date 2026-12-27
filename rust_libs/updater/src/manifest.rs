//! 发布清单：版本号、更新说明和各个包的大小、SHA-256，由发布流程用私钥签名。
//! 下载源只负责传文件，能不能装只看清单。
use crate::{fail, Error, Result};
use ed25519_dalek::{Signature, VerifyingKey};
use serde::Deserialize;

pub const FILE: &str = "jietuba-update.json";
pub const RELEASE_KEYS: &str = include_str!("../release_keys.txt");

/// `payload` 是清单的 JSON 原文，签名按字节验，所以不能先解析再写回。
#[derive(Deserialize)]
struct Envelope {
    payload: String,
    signature: String,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Package {
    pub name: String,
    pub size: u64,
    pub sha256: String,
}
#[derive(Clone, Debug, Deserialize)]
pub struct Manifest {
    pub tag_name: String,
    pub title: String,
    pub notes: String,
    pub published_at: String,
    pub packages: Vec<Package>,
}

fn invalid(message: impl Into<String>) -> Error {
    Error { code: "signature", message: message.into() }
}
fn bytes<const N: usize>(text: &str) -> Option<[u8; N]> {
    hex::decode(text).ok()?.try_into().ok()
}
fn parse_keys(text: &str) -> Result<Vec<VerifyingKey>> {
    text.lines()
        .map(str::trim)
        .filter(|line| !line.is_empty() && !line.starts_with('#'))
        .map(|line| bytes(line).and_then(|key| VerifyingKey::from_bytes(&key).ok()).ok_or_else(|| invalid("内置的发布公钥无效")))
        .collect()
}

/// 验过签名的清单。`tag` 是要更新到的版本，旧版本的清单签名同样有效，不能拿来顶替。
pub fn open(data: &[u8], keys: &str, tag: &str) -> Result<Manifest> {
    let envelope: Envelope = serde_json::from_slice(data).map_err(|_| invalid("发布清单格式无效"))?;
    let signature = bytes(&envelope.signature).map(|raw| Signature::from_bytes(&raw)).ok_or_else(|| invalid("发布清单的签名格式无效"))?;
    let payload = envelope.payload.as_bytes();
    if !parse_keys(keys)?.iter().any(|key| key.verify_strict(payload, &signature).is_ok()) {
        return fail("signature", "发布清单的签名不对");
    }
    let manifest: Manifest = serde_json::from_slice(payload).map_err(|_| invalid("发布清单内容无效"))?;
    if manifest.tag_name != tag {
        return fail("signature", format!("发布清单属于 {}，不是 {tag}", manifest.tag_name));
    }
    Ok(manifest)
}

impl Manifest {
    pub fn package(&self, name: &str) -> Result<&Package> {
        self.packages.iter().find(|package| package.name == name).ok_or_else(|| Error {
            code: "asset",
            message: format!("发布清单里没有 {name}"),
        })
    }
}

#[cfg(test)]
pub(crate) mod test_signing {
    use ed25519_dalek::{Signer, SigningKey};

    /// `seed` 不同就是不同的钥匙。
    pub fn public_key(seed: u8) -> String {
        hex::encode(SigningKey::from_bytes(&[seed; 32]).verifying_key().to_bytes())
    }
    pub fn sign(payload: &str, seed: u8) -> Vec<u8> {
        let signature = SigningKey::from_bytes(&[seed; 32]).sign(payload.as_bytes());
        serde_json::to_vec(&serde_json::json!({"payload": payload, "signature": hex::encode(signature.to_bytes())})).unwrap()
    }
}

#[cfg(test)]
mod tests {
    use super::test_signing::{public_key, sign};
    use super::*;

    const PAYLOAD: &str = r#"{"tag_name":"release-2.3.0","title":"2.3.0","notes":"修复","published_at":"2027-01-02T03:04:05Z",
        "packages":[{"name":"jietuba_lite-release-2.3.0-x64.zip","size":3,"sha256":"abc"}]}"#;

    fn code(data: &[u8], keys: &str, tag: &str) -> &'static str {
        open(data, keys, tag).unwrap_err().code
    }

    #[test]
    fn either_built_in_key_is_enough() {
        let keys = format!("# 说明\n{}\n\n{}\n", public_key(1), public_key(2));
        for seed in [1, 2] {
            let manifest = open(&sign(PAYLOAD, seed), &keys, "release-2.3.0").unwrap();
            assert_eq!((manifest.notes.as_str(), manifest.published_at.as_str()), ("修复", "2027-01-02T03:04:05Z"));
            assert_eq!(manifest.package("jietuba_lite-release-2.3.0-x64.zip").unwrap().size, 3);
            assert_eq!(manifest.package("jietuba_pp-release-2.3.0-x64.zip").unwrap_err().code, "asset");
        }
        assert_eq!(code(&sign(PAYLOAD, 3), &keys, "release-2.3.0"), "signature");
    }

    #[test]
    fn the_output_of_the_signing_script_is_accepted() {
        // scripts/sign_update.py 用一把测试钥匙签的。
        let signed = r#"{"payload": "{\"tag_name\": \"release-2.3.0\", \"title\": \"2.3.0\", \"notes\": \"- 修复 \\\"引号\\\"\\r\\n- 第二行\", \"published_at\": \"2027-01-02T03:04:05Z\", \"packages\": []}", "signature": "dc1949c83e6d46cb54a53919f40a1cf80e0e94b19fdc8cd6c245e6eb645bf30a6b97c2b342c30e1204076142362122c68b92aaf99d45a982b017ebf2647fc407"}"#;
        let manifest = open(signed.as_bytes(), "3713cd19d4173d9ee043e767b692021b52b686e7ee1fe707c846611ee229e209", "release-2.3.0").unwrap();
        assert_eq!(manifest.notes, "- 修复 \"引号\"\r\n- 第二行");
    }

    /// 少了公钥的版本发出去后再也更新不了。
    #[test]
    fn two_release_keys_are_built_in() {
        let keys = parse_keys(RELEASE_KEYS).unwrap();
        assert_eq!(keys.len(), 2);
        assert_ne!(keys[0], keys[1]);
    }

    #[test]
    fn an_edited_manifest_is_refused() {
        let signed = String::from_utf8(sign(PAYLOAD, 1)).unwrap();
        let edited = signed.replace("abc", "abd");
        assert_ne!(edited, signed);
        assert_eq!(code(edited.as_bytes(), &public_key(1), "release-2.3.0"), "signature");
        for data in ["", "<html>busy</html>", "{}", r#"{"payload":"{}","signature":"00"}"#] {
            assert_eq!(code(data.as_bytes(), &public_key(1), "release-2.3.0"), "signature", "{data}");
        }
    }

    #[test]
    fn the_manifest_of_another_release_is_refused() {
        assert_eq!(code(&sign(PAYLOAD, 1), &public_key(1), "release-2.4.0"), "signature");
    }

    #[test]
    fn a_build_without_keys_accepts_nothing() {
        assert_eq!(code(&sign(PAYLOAD, 1), "# 只有注释\n", "release-2.3.0"), "signature");
        assert_eq!(code(&sign(PAYLOAD, 1), "不是公钥\n", "release-2.3.0"), "signature");
    }
}
