//! Pix2Text-MFR INT8 单公式识别。复用 PP-OCR 的 ONNX Runtime，KV 缓存仅在本次解码有效。
use crate::models;
use image::{
    flat::{FlatSamples, SampleLayout},
    imageops, Rgb,
};
use ort::{
    session::Session,
    value::{DynValue, Tensor},
};
use std::{collections::HashMap, fs, path::Path};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const SIDE: usize = 384;
const UNRECOGNIZED: &str = "未识别到有效公式";
const MAX_TOKENS: usize = 512;
// 该模型以结束符作为解码器的首个输入。
const EOS: usize = 2;

pub struct Formula {
    encoder: Session,
    decoder: Session,
    cached: Session,
    vocab: Vec<Vec<u8>>,
}

fn session(path: &Path) -> Result<Session> {
    // 解码器频繁改变序列长度；避免为每种形状缓存分配计划和空闲线程忙等。
    Ok(Session::builder()?
        .with_intra_threads(2)?
        .with_intra_op_spinning(false)?
        .with_memory_pattern(false)?
        .commit_from_file(path)?)
}

// ByteLevel BPE 把不可打印字节映射到 U+0100 起的字符。先拼接字节，再按 UTF-8 解码。
fn vocabulary(json: &[u8]) -> Result<Vec<Vec<u8>>> {
    let tokenizer: serde_json::Value = serde_json::from_slice(json)?;
    if tokenizer["decoder"]["type"] != "ByteLevel" {
        return Err("不支持的公式词表类型".into());
    }
    let tokens = tokenizer["model"]["vocab"]
        .as_object()
        .ok_or("缺少公式词表")?;
    let mut bytes = HashMap::new();
    let mut next = 256;
    for b in 0..=255u8 {
        let code = match b {
            33..=126 | 161..=172 | 174..=255 => b as u32,
            _ => {
                next += 1;
                next - 1
            }
        };
        bytes.insert(char::from_u32(code).unwrap(), b);
    }
    if tokens.get("</s>").and_then(|id| id.as_u64()) != Some(EOS as u64) {
        return Err("公式词表结束符无效".into());
    }
    let mut vocab = vec![Vec::new(); tokens.len()];
    for (token, id) in tokens {
        let id = id.as_u64().ok_or("词表编号无效")? as usize;
        let entry = vocab.get_mut(id).ok_or("词表编号越界")?;
        if !entry.is_empty() || token.is_empty() {
            return Err("公式词表编号重复或内容为空".into());
        }
        for c in token.chars() {
            entry.push(*bytes.get(&c).ok_or("无效的 ByteLevel 字符")?);
        }
    }
    Ok(vocab)
}

fn preprocess(rgb: &[u8], width: u32, height: u32, stride: usize) -> Result<Vec<f32>> {
    let row = width as usize * 3;
    if width == 0 || height == 0 || stride < row {
        return Err("公式图像尺寸或步长无效".into());
    }
    // 直接借用 Qt 的 RGB888 行，允许行尾对齐填充，避免复制整张截图。
    let samples = FlatSamples {
        samples: rgb,
        layout: SampleLayout {
            height_stride: stride,
            ..SampleLayout::row_major_packed(3, width, height)
        },
        color_hint: None,
    };
    let image = samples.as_view::<Rgb<u8>>()?;
    let resized = imageops::resize(
        &image,
        SIDE as u32,
        SIDE as u32,
        imageops::FilterType::CatmullRom,
    );
    let mut input = vec![0.; 3 * SIDE * SIDE];
    for (i, p) in resized.pixels().enumerate() {
        for channel in 0..3 {
            input[channel * SIDE * SIDE + i] = p[channel] as f32 / 127.5 - 1.;
        }
    }
    Ok(input)
}

// 没有内容的图，模型也会输出成串的符号。与背景色明显不同的像素太少时直接判为没有公式。
fn blank(rgb: &[u8], width: u32, height: u32, stride: usize) -> bool {
    let pixels = || {
        (0..height as usize)
            .flat_map(move |y| rgb[y * stride..y * stride + width as usize * 3].chunks_exact(3))
    };
    let mut histograms = [[0usize; 256]; 3];
    for p in pixels() {
        for channel in 0..3 {
            histograms[channel][p[channel] as usize] += 1;
        }
    }
    // 各通道的中位数作背景色，深色背景同样适用。
    let half = (width as usize * height as usize).div_ceil(2);
    let background = histograms.map(|histogram| {
        let mut seen = 0;
        histogram
            .iter()
            .position(|&count| {
                seen += count;
                seen >= half
            })
            .unwrap_or(0) as i32
    });
    pixels()
        .filter(|p| (0..3).any(|c| (p[c] as i32 - background[c]).abs() > 48))
        .nth(7)
        .is_none()
}

// 认不出的内容会让解码陷入循环：末尾同一小段连续重复 16 次即判为没有公式。
fn looping(text: &[u8]) -> bool {
    const TIMES: usize = 16;
    (1..=32).any(|unit| {
        text.len() >= unit * TIMES && {
            let tail = &text[text.len() - unit * TIMES..];
            tail.chunks_exact(unit).all(|chunk| chunk == &tail[..unit])
        }
    })
}

impl Formula {
    pub fn open(dir: &Path) -> Result<Self> {
        if !crate::engine::runtime_loaded() {
            return Err("ONNX Runtime 尚未加载".into());
        }
        // 下载后文件也可能被替换。读取前再次检查类型和大小，避免加载异常大的词表。
        models::check_files(dir, &models::catalog().formula.files)?;
        let vocab = vocabulary(&fs::read(dir.join("tokenizer.json"))?)?;
        Ok(Self {
            encoder: session(&dir.join("encoder_model_quantized.onnx"))?,
            decoder: session(&dir.join("decoder_model_quantized.onnx"))?,
            cached: session(&dir.join("decoder_with_past_model_quantized.onnx"))?,
            vocab,
        })
    }

    pub fn recognize(
        &mut self,
        rgb: &[u8],
        width: u32,
        height: u32,
        stride: usize,
        cancelled: &dyn Fn() -> bool,
    ) -> Result<String> {
        let check_cancel = || -> Result<()> {
            if cancelled() {
                Err("公式识别已取消".into())
            } else {
                Ok(())
            }
        };
        check_cancel()?;
        let pixels = preprocess(rgb, width, height, stride)?;
        if blank(rgb, width, height, stride) {
            return Err(UNRECOGNIZED.into());
        }
        let input = Tensor::from_array(([1, 3, SIDE, SIDE], pixels))?;
        check_cancel()?;
        let encoded = self.encoder.run(ort::inputs![input])?;
        let hidden = encoded
            .get("last_hidden_state")
            .ok_or("公式模型缺少编码结果")?;
        let mut id = EOS;
        let mut cache: HashMap<String, DynValue> = HashMap::new();
        let mut text = Vec::new();
        for step in 0..MAX_TOKENS {
            check_cancel()?;
            let tokens = Tensor::from_array(([1, 1], vec![id as i64]))?;
            let outputs = if step == 0 {
                self.decoder
                    .run(ort::inputs!["input_ids" => tokens, "encoder_hidden_states" => hidden])?
            } else {
                let mut inputs = ort::inputs!["input_ids" => tokens];
                for (name, value) in &cache {
                    inputs.push((name.as_str().into(), value.into()));
                }
                self.cached.run(inputs)?
            };
            check_cancel()?;
            // 只借用 logits。ort rc.12 移除某项后再迭代会使剩余输出名与张量错位。
            let logits = outputs.get("logits").ok_or("模型缺少 logits")?;
            let (shape, scores) = logits.try_extract_tensor::<f32>()?;
            if **shape != [1, 1, self.vocab.len() as i64] {
                return Err("公式模型与词表大小不匹配".into());
            }
            if !scores.iter().all(|score| score.is_finite()) {
                return Err("公式模型输出异常".into());
            }
            id = scores
                .iter()
                .enumerate()
                .max_by(|a, b| a.1.total_cmp(b.1))
                .ok_or("空词表")?
                .0;
            if id == EOS {
                let result = std::str::from_utf8(&text)?.trim();
                if result.is_empty() || result.contains('\0') {
                    return Err(UNRECOGNIZED.into());
                }
                return Ok(format_latex(result));
            }
            if id >= 5 {
                // 跳过词表开头的特殊符号。
                text.extend_from_slice(&self.vocab[id]);
                if looping(&text) {
                    return Err(UNRECOGNIZED.into());
                }
            }
            // 第一步同时产生编码器和解码器 KV，之后只覆盖解码器 KV，张量直接移交。
            for (name, value) in outputs {
                if let Some(key) = name.strip_prefix("present.") {
                    cache.insert(format!("past_key_values.{key}"), value);
                }
            }
        }
        Err("公式解码达到 512 个符号仍未结束".into())
    }
}

// 只整理模型插入的水平空白，不改写命令、分组或换行。转义符和控制词作为整体读取。
fn format_latex(source: &str) -> String {
    let mut out = String::with_capacity(source.len());
    let mut rest = source;
    let mut prev = "";
    let mut unary = false;
    let mut text_depth = 0;
    while !rest.is_empty() {
        let next = rest.trim_start_matches(|c: char| c.is_ascii_whitespace());
        let gap = &rest[..rest.len() - next.len()];
        let Some(first) = next.chars().next() else {
            break;
        };
        let mut len = first.len_utf8();
        if first == '\\' {
            let tail = &next[1..];
            let word = tail.bytes().take_while(u8::is_ascii_alphabetic).count();
            len += if word > 0 {
                word
            } else {
                tail.chars().next().map_or(0, char::len_utf8)
            };
        }
        let token = &next[..len];
        rest = &next[len..];
        // 注释和逐字内容需要完整的 TeX 语法才能判断边界，保留原文。
        if matches!(token, "%" | "\\verb" | "\\url" | "\\href") {
            return source.to_owned();
        }
        if text_depth > 0 {
            out.push_str(gap);
            match token {
                "{" => text_depth += 1,
                "}" => text_depth -= 1,
                _ => (),
            }
        } else {
            if gap.contains(['\r', '\n']) {
                out.push_str(gap);
            } else if !gap.is_empty() && !unary && keep_space(prev, token) {
                out.push(' ');
            }
            if token == "{"
                && (prev.starts_with("\\text")
                    || matches!(prev, "\\mbox" | "\\hbox" | "\\fbox" | "\\label" | "\\tag"))
            {
                text_depth = 1;
            }
        }
        out.push_str(token);
        unary = matches!(token, "+" | "-")
            && matches!(
                prev,
                "" | "{" | "(" | "[" | "=" | "<" | ">" | "&" | "^" | "_" | ","
            );
        prev = token;
    }
    out
}

fn keep_space(left: &str, right: &str) -> bool {
    if matches!(left, "{" | "(" | "[" | "^" | "_") || matches!(right, "}" | ")" | "]" | "^" | "_") {
        return false;
    }
    // 防止 \alpha x 变成另一个命令 \alphax。矩阵分隔符和运算符保留可读间距。
    const OPERATORS: &[&str] = &[
        "+",
        "-",
        "=",
        "<",
        ">",
        "&",
        r"\\",
        r"\cdot",
        r"\times",
        r"\pm",
        r"\to",
        r"\leq",
        r"\geq",
        r"\neq",
        r"\in",
        r"\cap",
        r"\cup",
        r"\Rightarrow",
        r"\approx",
    ];
    (left.starts_with('\\')
        && left.as_bytes().last().is_some_and(u8::is_ascii_alphabetic)
        && right.starts_with(|c: char| c.is_alphanumeric()))
        || left == ","
        || OPERATORS.contains(&left)
        || OPERATORS.contains(&right)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formats_math_without_merging_commands() {
        for (raw, expected) in [
            (r"e ^ { i \pi } + 1 = 0", r"e^{i\pi} + 1 = 0"),
            (r"y = - x + e ^ { - x }", r"y = -x + e^{-x}"),
            (
                r"\frac { a _ { 1 2 } } { \sqrt [ 3 ] { x + y } }",
                r"\frac{a_{12}}{\sqrt[3]{x + y}}",
            ),
            (
                r"\alpha x + \operatorname { s i n } ( t )",
                r"\alpha x + \operatorname{sin}(t)",
            ),
            (
                r"\begin{matrix} a & b \\ c & d \end{matrix}",
                r"\begin{matrix}a & b \\ c & d\end{matrix}",
            ),
            (r"x \, d x \quad y \ z", r"x\,dx\quad y\ z"),
            (
                r"x _ { i } = \text { a  {b c} \} 中文 }",
                r"x_{i} = \text{ a  {b c} \} 中文 }",
            ),
            ("a ^ 2\n+ b", "a^2\n+ b"),
            ("\\text\n{a  b} + x _ 1", "\\text\n{a  b} + x_1"),
            (r"\verb|a b| + x", r"\verb|a b| + x"),
        ] {
            assert_eq!(format_latex(raw), expected);
            assert_eq!(format_latex(expected), expected);
        }
    }

    #[test]
    fn padded_rgb() {
        let pixels = preprocess(&[255, 0, 0, 88, 255, 0, 0], 1, 2, 4).unwrap();
        assert!(pixels[..SIDE * SIDE].iter().all(|&x| x == 1.));
        assert!(pixels[SIDE * SIDE..].iter().all(|&x| x == -1.));
        assert_eq!(
            pixels,
            preprocess(&[255, 0, 0, 255, 0, 0], 1, 2, 3).unwrap()
        );
        assert!(preprocess(&[0; 6], 1, 2, 4).is_err());
        assert!(preprocess(&[0; 6], 1, 2, 2).is_err());
    }

    #[test]
    fn nearly_uniform_images_are_blank() {
        let white = vec![255u8; 30 * 10 * 3];
        assert!(blank(&white, 30, 10, 90));
        let noisy: Vec<u8> = (0..30 * 10 * 3).map(|i| 20 + (i % 7) as u8 * 5).collect();
        assert!(blank(&noisy, 30, 10, 90));
        let mut marked = white.clone();
        marked[..7 * 3].fill(0);
        assert!(blank(&marked, 30, 10, 90));
        marked[7 * 3..8 * 3].fill(0);
        assert!(!blank(&marked, 30, 10, 90));
        // 行尾填充不算像素。
        let mut padded = vec![255u8; 8 * 16];
        for row in padded.chunks_exact_mut(16) {
            row[12..].fill(0);
        }
        assert!(blank(&padded, 4, 8, 16));
    }

    #[test]
    fn only_long_repetition_counts_as_looping() {
        let unit = r"\chi _ { \pm } ";
        assert!(!looping(unit.repeat(15).as_bytes()));
        assert!(looping(format!(r"\fbox{{ {}", unit.repeat(16)).as_bytes()));
        assert!(looping(r"\pm ".repeat(16).as_bytes()));
        let matrix = format!(
            r"\begin{{matrix}}{}\end{{matrix}}",
            ([r"0 & "; 9].concat() + r"0 \\ ").repeat(10)
        );
        let sum = (1..=40)
            .map(|i| format!("a_{{{i}}} x^{{{i}}}"))
            .collect::<Vec<_>>()
            .join(" + ");
        for formula in [matrix, sum] {
            assert!((1..=formula.len()).all(|end| !looping(&formula.as_bytes()[..end])));
        }
    }

    #[test]
    fn byte_level_tokens() {
        let json = serde_json::json!({
            "decoder": {"type": "ByteLevel"},
            "model": {"vocab": {"<pad>":0, "<s>":1, "</s>":2, "<unk>":3, "<mask>":4,
                                "Ġx":5, "Ċ":6, "Ï":7, "Ģ":8}}
        });
        let vocab = vocabulary(json.to_string().as_bytes()).unwrap();
        assert_eq!(vocab[5], b" x");
        assert_eq!(vocab[6], b"\n");
        assert_eq!(vocab[7..].concat(), "π".as_bytes());
    }

    #[test]
    fn rejects_invalid_vocabulary() {
        for tokens in [
            serde_json::json!({"x":0}),
            serde_json::json!({"x":0, "y":0, "</s>":2}),
            serde_json::json!({"x":0, "y":3, "</s>":2}),
        ] {
            let json =
                serde_json::json!({"decoder":{"type":"ByteLevel"}, "model":{"vocab":tokens}});
            assert!(vocabulary(json.to_string().as_bytes()).is_err());
        }
    }
}
