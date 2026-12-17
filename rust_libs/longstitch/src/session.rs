//! 增量拼接会话：逐帧推入截图，会话内只保留拼接结果的像素和逐行哈希。
//!
//! 每帧只处理新帧本身：行哈希只算新帧，已拼好的部分不重算。
//! 会话记着最新一帧在结果里的位置，下一帧先在它附近找，回滚到哪都能定位。
//! 帧落在已拼内容之内只更新位置；伸出结果开头或末尾，就在那一头接上，两个方向都能长。
//! 帧正好停在结果一头时，那一头对不上的行换成这一帧的（停下后才加载出来的内容）。
//! 每行算两种哈希，先按逐像素指纹找位置，找不到再按平均色哈希找（见 `RowHashes`）；
//! 位置要有能单独定位的行支撑，只零星对上一小段时视为不重叠，不硬接。
//! 都找不到、或找到的位置整帧一比对不上时，在上一帧附近按像素相近再找（见 `locate_similar`）。
//! 帧里一侧有不跟着滚的侧栏时，只按跟着滚的列找（见 `moving_columns`）。
//! 输入输出用 BGRA（Windows 截屏的原生布局），内部按 RGBA 存放以复用行哈希。

use std::collections::HashMap;

use rayon::prelude::*;

use crate::error::StitchError;
use crate::hash::{compute_row_fingerprints_cols, compute_row_hashes_cols, effective_width};
use crate::lcs::find_top_common_runs;

/// 这一帧之前的滚动方向（往下即结果行号增大），用来在几个候选之间取舍。
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Heading {
    Down,
    Up,
}

/// 一帧推入后的结论。
///
/// 伸出开头：结果先去掉顶部 `head_cut` 行，再把新帧前 `head_rows` 行接在最前面；
/// 伸出末尾：结果截到 `keep` 行，再接上新帧从 `skip` 行开始的部分；
/// 落在已拼内容之内：结果不变，`keep` 为原高度、`skip` 为帧高；贴着结果一头且那一头变了时同上替换。
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PushOutcome {
    pub head_cut: usize,
    pub head_rows: usize,
    pub keep: usize,
    pub skip: usize,
    /// 这一帧第 0 行在更新后的结果里的行号。
    pub top: usize,
}

/// 一次推入要找的位置：新帧的像素、行哈希和取舍条件。
#[derive(Clone, Copy)]
struct Query<'a> {
    frame: &'a [u8],
    /// 帧在 `cols` 列上的行哈希。
    frame_rows: &'a RowHashes,
    /// 结果从第 `result_start` 行起在 `cols` 列上的行哈希；不是整个结果时只在这一段里找。
    result: &'a RowHashes,
    result_start: usize,
    /// 参与定位和按像素比较的列 [start, end)。
    cols: (usize, usize),
    /// 这一帧顶部、底部固定栏的行数，不参与定位。
    bars: (usize, usize),
    /// 与上一帧同一位置完全相同的顶部、底部行数，按像素比较时不看：大片空白里的固定栏会被 `bars` 漏掉，
    /// 而整帧一比，没动的固定栏总是在「没滚动」的位置最像。
    unchanged: (usize, usize),
    /// 至少一半的行与上一帧同一位置完全相同。
    mostly_unchanged: bool,
    /// 只接受至少有 `CREDIBLE_UNIQUE_ROWS` 行能单独定位的位置，不随帧放宽，也不按长段凑合。
    strict: bool,
    heading: Option<Heading>,
    ignore_img1_top_ratio: f32,
    ignore_img1_bottom_ratio: f32,
    debug: bool,
}

/// 一个重叠候选：结果第 `start_i` 行起与帧第 `start_j` 行起连续 `len` 行相同。
#[derive(Clone, Copy, Debug)]
struct Placement {
    start_i: usize,
    start_j: usize,
    len: usize,
}

impl Placement {
    /// 帧第 0 行对应的结果行号；帧伸出结果开头时为负。
    fn top(&self) -> isize {
        self.start_i as isize - self.start_j as isize
    }
}

/// 重叠里至少要有这么多行能单独定位（在搜索范围和新帧里都只出现一次）才算可信。
/// 空白行、一列条目里相同的部分到处都对得上，不能当作位置的证据。
const CREDIBLE_UNIQUE_ROWS: usize = 8;

/// 每次搜索最多看这么多个候选。几乎一样的条目、段落间的空白都能凑出许多段假匹配，候选少了真正的重叠会被挤掉。
const CANDIDATES: usize = 32;

/// 不够可信的位置至少要有这么多能单独定位的行才接受。没有这样的行时，只有占这一帧四分之一以上的长段
/// （条目完全重复、大片空白）才按方向取：几乎一样的条目里各条目相同的部分、段落之间的空白，
/// 贴着结果边缘都能凑出一小段，这一帧和已拼内容根本不重叠时也对得上。
const WEAK_UNIQUE_ROWS: usize = 2;

/// 重叠区里一小块对不上（光标悬停的高亮、闪烁的光标）会把匹配段截断。长图这一头至少这么多行与新帧对得上、
/// 且不是一片纯色时，说明这一头本来就对，原有的行不换；纯色的固定栏错开几行也对得上，所以要看不同的行数。
const EDGE_MATCH_ROWS: usize = 16;
const EDGE_DISTINCT_ROWS: usize = 4;

/// 行哈希忽略右侧的宽度至少为帧宽的这几分之一：截图区比滚动条宽出一截时，滚动条落在常规的右侧忽略区之外，
/// 滑块一动指纹就对不上，平均色也会跟着变，在几乎一样的条目里凑出假的「只出现一次」的行。
const IGNORE_RIGHT_DIVISOR: u32 = 10;

/// 按像素相近找位置时，每行按这么宽一段求亮度和来比，帧里最多取这么多行。
const SIMILAR_BIN: usize = 8;
const SIMILAR_SAMPLE_ROWS: usize = 256;
/// 一行平均每像素每通道差不超过这么多就算对上：同一内容换了抗锯齿只差零点几，错开一行就差好几。
const SIMILAR_ROW_DIFF: f32 = 2.0;
/// 一行亮度分段的起伏不超过这么多（每像素每通道）就是空白行，哪里都对得上，不算数。
const SIMILAR_FLAT: u32 = 2;
/// 按像素找到的位置至少要有这么多行对上。
const SIMILAR_MIN_ROWS: usize = 8;
/// 比了这么多行、又有这么大比例对上的最好位置，才有资格把「明显差得多」的位置排除在对手之外：
/// 只对上一半多的位置（一部分各自滚动的画面）本身就不可信，别处对上三成多也得当对手。
const SIMILAR_EVIDENCE_ROWS: usize = 32;
const SIMILAR_EVIDENCE_RATE: f32 = 2.0 / 3.0;
/// 明显差得多：对上的行比例不到最好位置的这个倍数，或平均差比最好的大这么多倍（再加一个下限，
/// 最好的位置几乎逐像素相同时倍数没有意义）。真正的对手（重复内容）和最好的位置差不多好，错开几行的位置差得多。
const SIMILAR_RIVAL_RATE_FACTOR: f32 = 0.6;
const SIMILAR_RIVAL_MEAN_FACTOR: f32 = 8.0;
const SIMILAR_RIVAL_MEAN_FLOOR: f32 = 0.5;
/// 对手自己对上的行至少要占它比较的行的这个比例：大片重叠里零星对上几行（最好的位置只比了十几行时，
/// 几行就够「过半」）说明不了它像。
const SIMILAR_RIVAL_MIN_RATE: f32 = 0.25;
/// 按分段比较时，一段比所在行的中位数亮或暗这么多（每像素每通道平均）算「有内容」；两边都没内容的段不参与，
/// 大片空白不会把哪里都摊成很像。
const FIT_INK: f32 = 4.0;
/// 两段相差超过这么多（每像素每通道平均）算对不上：轻微的像素抖动、换了抗锯齿差不到这么多，文字错开一两行就差得多。
const FIT_DIFF: f32 = 4.0;
/// 对不上的段占有内容的段的比例不超过这么多才接受。
const FIT_MAX_SCORE: f32 = 0.3;
/// 别处的比例不超过最好位置的这么多倍（再加一点余量），就说明像它的不止一处（重复内容、隔一个周期）：
/// 真位置几乎全对上，错开的位置对不上一大片；根本不重叠时各处都是碰巧对上一部分，彼此差不出几倍。
/// 余量要盖住「错开几行只差一点」：几乎一样的列表里错开 3 行仍只有一成多对不上，这块内容错开也像。
const FIT_RIVAL_FACTOR: f32 = 3.0;
const FIT_RIVAL_FLOOR: f32 = 0.1;
/// 有内容的段至少这么多，比例才有意义。
const FIT_MIN_SEGMENTS: u32 = 64;
/// 最好的位置比到的段至少占帧里有内容、又变了的段的这个比例才接受：比较时至少重叠四分之一帧，内容均匀时
/// 比到的也有这么多；只比到一小部分（重叠的一截正好空白多）时，几乎一样的列表里的别名位置能比真位置对得还好。
const FIT_MIN_SHARE: f32 = 0.2;
/// 比例超过 `FIT_MAX_SCORE` 但不超过这么多时，只有别处都比它差这么多倍才接受：画面里有一块落后、换了抗锯齿时
/// 真位置也会有三成多对不上，但它仍是唯一说得过去的地方；根本不重叠时各处碰巧对上的比例差不了这么多。
const FIT_LONE_MAX_SCORE: f32 = 0.45;
const FIT_LONE_SEPARATION: f32 = 1.5;
/// 按行比较印证不了时，错开两行以外的位置都至少这么多段对不上才接受。
const FIT_CLEAR_SECOND: f32 = 0.5;

fn distinct_rows(hashes: &[u64]) -> usize {
    let mut sorted = hashes.to_vec();
    sorted.sort_unstable();
    sorted.dedup();
    sorted.len()
}

/// 一行 RGBA 像素从左起每 `SIMILAR_BIN` 个像素的 R+G+B 之和，共 `bins` 段。
fn brightness_profile(row: &[u8], bins: usize) -> Vec<u32> {
    row.chunks_exact(SIMILAR_BIN * 4)
        .take(bins)
        .map(|bin| bin.chunks_exact(4).map(|p| p[0] as u32 + p[1] as u32 + p[2] as u32).sum())
        .collect()
}

/// 一处位置上重叠部分的比较：比了多少行（只算取样的、有内容的行），其中多少行对上，平均差多少。
#[derive(Clone, Copy, Debug)]
struct Similarity {
    matched: usize,
    compared: usize,
    mean: f32,
}

impl Similarity {
    /// 四分之三以上的行对上算像。
    fn alike(&self) -> bool {
        self.matched * 4 >= self.compared * 3
    }

    /// 按像素找到的位置本身说得过去：至少 `SIMILAR_MIN_ROWS` 行、一半以上的行对上。
    fn plausible(&self) -> bool {
        self.matched >= SIMILAR_MIN_ROWS && self.matched * 2 >= self.compared
    }
}

/// 一处位置上按分段的比较：有内容的段有多少、其中对不上的有多少、比了多少行。
#[derive(Clone, Copy, Debug)]
struct Fit {
    mismatched: u32,
    informative: u32,
    rows: u32,
}

impl Fit {
    fn score(&self) -> f32 {
        if self.informative == 0 { f32::MAX } else { self.mismatched as f32 / self.informative as f32 }
    }

    fn usable(&self) -> bool {
        self.informative >= FIT_MIN_SEGMENTS && self.rows as usize >= SIMILAR_MIN_ROWS
    }
}

/// 每行各段亮度的中位数，判断一段有没有内容时作这一行的底色。
fn row_median(profile: &[u32]) -> u32 {
    let mut sorted = profile.to_vec();
    sorted.sort_unstable();
    sorted.get(sorted.len() / 2).copied().unwrap_or(0)
}

/// 帧里参与比较的行 [start, end) 的亮度分段（按行号减 `start` 存放），以及其中均匀取样、不是空白的行号。
/// 分段从第 `left` 列起。
struct SampledFrame {
    profiles: Vec<Vec<u32>>,
    medians: Vec<u32>,
    rows: Vec<usize>,
    bins: usize,
    left: usize,
    start: usize,
    end: usize,
}

impl SampledFrame {
    /// 一行整行像素按这一帧的分法求亮度分段。
    fn profile(&self, row: &[u8]) -> Vec<u32> {
        brightness_profile(&row[self.left * 4..], self.bins)
    }

    /// 逐行比较：局部的差别（悬停高亮、随滚动错位的元素）只让那几行对不上，不拖垮整帧。
    fn tally<'a>(&self, pairs: impl Iterator<Item = (&'a Vec<u32>, &'a Vec<u32>)>) -> Similarity {
        let per_row = (self.bins * SIMILAR_BIN * 3) as f32;
        let (mut matched, mut compared, mut sum) = (0, 0, 0.0);
        for (a, b) in pairs {
            let difference = a.iter().zip(b).map(|(a, b)| a.abs_diff(*b) as u64).sum::<u64>() as f32 / per_row;
            compared += 1;
            sum += difference;
            if difference <= SIMILAR_ROW_DIFF {
                matched += 1;
            }
        }
        Similarity { matched, compared, mean: if compared > 0 { sum / compared as f32 } else { 0.0 } }
    }

    /// 帧放在 `top` 时与结果 [lo, hi) 行（亮度分段为 `result`）的重叠部分；重叠不足 `min_overlap` 行时为 None。
    fn similarity(&self, result: &[Vec<u32>], lo: isize, hi: isize, top: isize, min_overlap: isize) -> Option<Similarity> {
        let first = (self.start as isize).max(lo - top);
        let last = (self.end as isize).min(hi - top);
        if last - first < min_overlap {
            return None;
        }
        let rows = self.rows.iter().map(|&j| j as isize).filter(|j| (first..last).contains(j));
        Some(self.tally(rows.map(|j| (&self.profiles[j as usize - self.start], &result[(top + j - lo) as usize]))))
    }

    /// 帧放在 `top` 时按分段比较重叠部分：只数两边至少一边有内容、且和最近接上的那一帧同一位置相比变了的段，看其中多少段对不上。
    /// 原地没变的段（不跟着滚的侧栏、固定栏）在哪个位置都对不上或都对得上，说明不了位置。
    /// 一段里几个像素的抖动摊到 8 个像素上差不到阈值，文字错开一行就有整笔对不上。
    fn fit(&self, result: &[Vec<u32>], medians: &[u32], changed: &[Vec<bool>], lo: isize, hi: isize, top: isize, min_overlap: isize) -> Option<Fit> {
        let first = (self.start as isize).max(lo - top);
        let last = (self.end as isize).min(hi - top);
        if last - first < min_overlap {
            return None;
        }
        let unit = (SIMILAR_BIN * 3) as f32;
        let (ink, diff) = ((FIT_INK * unit) as u32, (FIT_DIFF * unit) as u32);
        let mut fit = Fit { mismatched: 0, informative: 0, rows: 0 };
        for j in self.rows.iter().map(|&j| j as isize).filter(|j| (first..last).contains(j)) {
            let (a, a_floor) = (&self.profiles[j as usize - self.start], self.medians[j as usize - self.start]);
            let r = (top + j - lo) as usize;
            let (b, b_floor) = (&result[r], medians[r]);
            let moved = &changed[j as usize - self.start];
            fit.rows += 1;
            for ((&x, &y), &moved) in a.iter().zip(b).zip(moved) {
                if moved && (x.abs_diff(a_floor) > ink || y.abs_diff(b_floor) > ink) {
                    fit.informative += 1;
                    if x.abs_diff(y) > diff {
                        fit.mismatched += 1;
                    }
                }
            }
        }
        Some(fit)
    }
}

/// 按分段比较的最好位置本身站得住：对不上的不超过 `FIT_MAX_SCORE`，或稍多一些、但错开两行以外最好的比例
/// （`second`）也差得多；而且比到了帧里有内容又变了的 `moved` 段里足够多的一部分。
fn fit_holds(best: &Fit, second: f32, moved: u32) -> bool {
    let score = best.score();
    let alone = score <= FIT_LONE_MAX_SCORE && second >= score * FIT_LONE_SEPARATION;
    (score <= FIT_MAX_SCORE || alone) && best.informative as f32 >= moved as f32 * FIT_MIN_SHARE
}

/// 按分段比较找到的 `top` 有旁证：它就是按行比较找到的那一处（`row_top`，相差两行以内），而按行比较本身说得过去、
/// 只是因为别处也像才没接受，两种比法互相印证；或者错开两行以外最好的比例（`second`）也有一半对不上。
/// 重复的条目、悬停高亮下，按分段比较单独找到的别处多半是别名，别处也只差一点；真位置之外，文字错开就整片对不上。
fn fit_confirmed(top: isize, best: &Fit, second: f32, row_top: isize, row_best: &Similarity) -> bool {
    let agrees = row_best.plausible() && (top - row_top).abs() <= 2;
    agrees || best.score() <= FIT_MAX_SCORE && second >= FIT_CLEAR_SECOND
}

/// 按分段比较时另一处也像：本身说得过去（不超过 `FIT_LONE_MAX_SCORE`）、比例又和最好的位置差不出几倍（重复内容、
/// 隔一个周期；根本不重叠时各处碰巧对上的比例也差不多；错开几行仍一路缓缓变差，说明这块内容错开也像）；
/// 对不上一大半的位置不算，否则最好的位置稍差一点时到处都是对手。行哈希已经指出的位置（`pinned`）只要本身够格就算，
/// 最好的位置只是一个逐行对上的别名时不能把它压过去。错开一两行的是同一处，不算。
fn has_rival_fit(scores: &[(isize, Fit)], top: isize, best: &Fit, pinned: Option<isize>) -> bool {
    scores.iter().filter(|s| (s.0 - top).abs() > 2 && s.1.usable()).any(|s| {
        let close = s.1.score() <= (best.score() * FIT_RIVAL_FACTOR + FIT_RIVAL_FLOOR).min(FIT_LONE_MAX_SCORE);
        close || pinned.is_some_and(|p| (s.0 - p).abs() <= 2) && s.1.score() <= FIT_MAX_SCORE
    })
}

/// 另一处也像（哪怕只重叠一小段）就说明像它的不止一处：重复的条目、周期比一帧还长的重复内容。
/// 错开几行的位置靠竖笔画、平滑的内容也能对上不少行，但对上的行比例低得多、或平均差大得多；
/// 最好的位置比了足够多的行、又大都对上时，这样的位置不当对手。重复内容里的另一处和最好的位置差不多好，照旧算。
/// `pinned` 是行哈希已经指出的位置：它不是零星的假位置，最好的位置对不上多少时不能被一个逐行对上的别名压过去，不排除。
fn has_rival(scores: &[(isize, Similarity)], top: isize, best: &Similarity, pinned: Option<isize>) -> bool {
    let rate = |s: &Similarity| s.matched as f32 / s.compared.max(1) as f32;
    let strong = best.compared >= SIMILAR_EVIDENCE_ROWS && rate(best) >= SIMILAR_EVIDENCE_RATE;
    let clearly_worse = |r: &Similarity, at: isize| {
        strong
            && pinned.is_none_or(|p| (at - p).abs() > 2)
            && (rate(r) < rate(best) * SIMILAR_RIVAL_RATE_FACTOR || r.mean >= best.mean * SIMILAR_RIVAL_MEAN_FACTOR + SIMILAR_RIVAL_MEAN_FLOOR)
    };
    scores.iter().filter(|s| (s.0 - top).abs() > 2).any(|s| {
        let r = &s.1;
        let alike_enough = r.matched * 2 > best.matched && rate(r) >= SIMILAR_RIVAL_MIN_RATE;
        !clearly_worse(r, s.0) && (alike_enough || r.compared >= SIMILAR_MIN_ROWS && r.alike())
    })
}

fn occurrences(hashes: &[u64]) -> HashMap<u64, u32> {
    let mut counts = HashMap::with_capacity(hashes.len());
    for &h in hashes {
        *counts.entry(h).or_insert(0) += 1;
    }
    counts
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum HashKind {
    Exact,
    Coarse,
    /// 位置按像素相近找到；接缝仍按逐像素指纹判断。
    Similar,
}

/// 每行的两种哈希。`exact` 是逐像素指纹，只差几个字的行（文件列表、表格）也分得开，但渲染上的细微差别也会让它对不上；
/// `coarse` 是整行平均色量化，容得下这些差别，几乎一样的行却会算成同一行。
#[derive(Default)]
struct RowHashes {
    exact: Vec<u64>,
    coarse: Vec<u64>,
}

impl RowHashes {
    fn len(&self) -> usize {
        self.coarse.len()
    }

    fn of(&self, kind: HashKind) -> &[u64] {
        match kind {
            HashKind::Exact | HashKind::Similar => &self.exact,
            HashKind::Coarse => &self.coarse,
        }
    }

    fn drop_head(&mut self, cut: usize) {
        self.exact.drain(..cut);
        self.coarse.drain(..cut);
    }

    fn truncate(&mut self, keep: usize) {
        self.exact.truncate(keep);
        self.coarse.truncate(keep);
    }

    /// 把 `frame` 的前 `rows` 行接在最前面。
    fn prepend(&mut self, frame: &RowHashes, rows: usize) {
        self.exact.splice(0..0, frame.exact[..rows].iter().copied());
        self.coarse.splice(0..0, frame.coarse[..rows].iter().copied());
    }

    /// 接上 `frame` 从 `skip` 行开始的部分。
    fn append(&mut self, frame: &RowHashes, skip: usize) {
        self.exact.extend_from_slice(&frame.exact[skip..]);
        self.coarse.extend_from_slice(&frame.coarse[skip..]);
    }
}

/// 找到的位置、所用的行哈希和固定栏行数。
type Found = ((Placement, HashKind), (usize, usize));

pub struct StitchSession {
    width: u32,
    frame_height: u32,
    ignore_right_pixels: u32,
    ignore_top_pixels: u32,
    min_overlap_ratio: f32,
    /// 拼接结果按推入顺序分段存放的整行像素（RGBA）。不用一整块缓冲：
    /// 整块追加会按倍数预留容量、扩容时新旧两块并存，长截图的内存峰值会成倍放大。
    segments: Vec<Vec<u8>>,
    rows: RowHashes,
    /// 最新一帧第 0 行在结果里的行号。
    position: usize,
    /// 最近一次位置变化的方向。调用方不知道这一帧的滚动方向时（手动截图、键盘翻页）按它取舍。
    last_move: Option<Heading>,
    /// 上一次推入的帧的逐像素指纹（不论接没接上），用来认出固定栏。
    last_frame: Vec<u64>,
    /// 最近接上的一帧（第 0 行在 `position`）的像素，按分段比较时用来认出这一帧里原地没变的部分。
    placed_frame: Vec<u8>,
    /// 最近一次真正挪了位置的帧所用的固定栏行数；还没挪过时为 `None`。
    settled_bars: Option<(usize, usize)>,
}

impl StitchSession {
    pub fn new(
        width: u32,
        frame_height: u32,
        ignore_right_pixels: u32,
        ignore_top_pixels: u32,
        min_overlap_ratio: f32,
    ) -> Result<Self, StitchError> {
        if width == 0 || frame_height == 0 {
            return Err(StitchError::InvalidFrame(format!(
                "frame size must be positive, got {width}x{frame_height}"
            )));
        }
        Ok(Self {
            width,
            frame_height,
            ignore_right_pixels,
            ignore_top_pixels,
            min_overlap_ratio,
            segments: Vec::new(),
            rows: RowHashes::default(),
            position: 0,
            last_move: None,
            last_frame: Vec::new(),
            placed_frame: Vec::new(),
            settled_bars: None,
        })
    }

    pub fn width(&self) -> u32 {
        self.width
    }

    /// 当前拼接结果的行数，尚未推入任何帧时为 0。
    pub fn height(&self) -> usize {
        self.rows.len()
    }

    /// 最近一次位置变化的方向；还没移动过时为 `None`。
    pub fn last_move(&self) -> Option<Heading> {
        self.last_move
    }

    fn stride(&self) -> usize {
        self.width as usize * 4
    }

    /// 推入一帧 BGRA 截图。第一帧只作为起点；无重叠时返回 `NoOverlap`，会话保持不变。
    ///
    /// `heading` 是这一帧之前的滚动方向，不知道时传 `None`，按最近一次位置变化的方向取舍。
    pub fn push_bgra(
        &mut self,
        bgra: &[u8],
        heading: Option<Heading>,
        ignore_img1_top_ratio: f32,
        ignore_img1_bottom_ratio: f32,
        debug: bool,
    ) -> Result<PushOutcome, StitchError> {
        let frame = self.bgra_to_rgba(bgra)?;
        let full = self.full_cols();
        let frame_rows = self.row_hashes(&frame, full);

        if self.rows.len() == 0 {
            self.placed_frame = frame.clone();
            self.segments = vec![frame];
            self.last_frame = frame_rows.exact.clone();
            self.rows = frame_rows;
            self.position = 0;
            self.last_move = None;
            return Ok(PushOutcome { head_cut: 0, head_rows: 0, keep: 0, skip: 0, top: 0 });
        }

        let query = Query {
            frame: &frame,
            frame_rows: &frame_rows,
            result: &self.rows,
            result_start: 0,
            cols: full,
            bars: self.fixed_bars(&frame_rows.exact),
            unchanged: self.unchanged_edges(&frame_rows.exact),
            mostly_unchanged: self.mostly_unchanged(&frame_rows.exact),
            heading: heading.or(self.last_move),
            ignore_img1_top_ratio,
            ignore_img1_bottom_ratio,
            strict: false,
            debug,
        };
        let mut located = self.find(&query);
        if let Some(cols) = self.moving_columns(&frame) {
            // 按整行比，不动的侧栏在「没滚动」的位置、以及之前某一帧接上的位置都对得上一截，真位置反倒对不上：
            // 再只按跟着滚的列找，找到就用它，找不到仍用按整行找到的。
            // 原地变了一块（悬停高亮）时两侧也不动，剩下的列可能大半空白，所以只认有足够多能单独定位的行支撑的位置
            let (lo, hi) = window_around(self.position, self.frame_height as usize, self.frame_height as usize, self.height());
            let (moving_rows, result) = (self.row_hashes(&frame, cols), self.result_hashes(lo, hi, cols));
            if debug {
                println!("  🔍 两侧有不动的侧栏，只看第 [{}:{}) 列再找", cols.0, cols.1);
            }
            let narrowed = Query { frame_rows: &moving_rows, result: &result, result_start: lo, cols, strict: true, ..query };
            // 附近找不到时在整个结果里找（跳回开头、末尾），这几列的行哈希这时才算
            let found = self.find(&narrowed).or_else(|_| {
                let whole = self.result_hashes(0, self.height(), cols);
                self.find(&Query { result: &whole, result_start: 0, ..narrowed })
            });
            if let Ok(found) = found {
                // 按整行找到的是挪了的位置、跟着滚的列在那里也对得上时仍用它：这几列再找时可能靠固定栏接到了结果开头
                let ((moved, _), _) = &found;
                let keep = located.as_ref().is_ok_and(|((placement, _), bars)| {
                    let at = placement.top();
                    at == moved.top() || at != self.position as isize && self.looks_alike(&Query { bars: *bars, ..narrowed }, at)
                });
                if !keep {
                    located = Ok(found);
                }
            }
        }
        self.last_frame = frame_rows.exact.clone();
        let ((placement, kind), bars) = located?;
        if placement.top() != self.position as isize {
            self.settled_bars = Some(bars);
        }
        let outcome = self.commit(placement, kind, &frame, &frame_rows);
        self.placed_frame = frame;
        Ok(outcome)
    }

    /// 找出这一帧的位置和所用的固定栏：先按行哈希找；没找到，或找到的位置整帧一比对不上时，按像素相近再找。
    fn find(&self, query: &Query) -> Result<Found, StitchError> {
        let mut located = self.locate(query).map(|found| (found, query.bars));
        if let (Err(_), Some(settled)) = (&located, self.settled_bars) {
            // 没滚动、只是一部分原地变了（停下后才加载出来）时，没变的那截也像固定栏；
            // 比之前滚动时认出的高，就按之前的再找一次
            let bars = (query.bars.0.min(settled.0), query.bars.1.min(settled.1));
            if bars != query.bars {
                located = self.locate(&Query { bars, ..*query }).map(|found| (found, bars));
            }
        }
        // 行哈希没找到，或找到的位置整帧一比对不上：按像素相近再找，找到可信的才用。
        // 行哈希说没滚动、且大半行确实和上一帧一样时不复核：那些行是没动的内容，剩下能比的只有原地变了的那几行。
        // 大半行都变了却说没滚动，多半是画面里有一块不跟着滚（侧栏、输入框）在原地对上了，要复核
        let alike = match &located {
            Ok(((placement, _), bars)) => {
                placement.top() == self.position as isize && query.mostly_unchanged
                    || self.looks_alike(&Query { bars: *bars, ..*query }, placement.top())
            }
            Err(_) => false,
        };
        if !alike {
            let hash_top = located.as_ref().ok().map(|((found, _), _)| found.top());
            if let Some(placement) = self.locate_similar(query, hash_top) {
                if located.as_ref().map_or(true, |((found, _), _)| found.top() != placement.top()) {
                    located = Ok(((placement, HashKind::Similar), query.bars));
                }
            }
        }
        located
    }

    /// 至少一半的行与上一帧同一位置完全相同。
    fn mostly_unchanged(&self, frame: &[u64]) -> bool {
        frame.iter().zip(&self.last_frame).filter(|(a, b)| a == b).count() * 2 >= frame.len()
    }

    /// 与上一帧同一位置完全相同的顶部、底部连续行数：内容滚动了而这些行没动，是固定的标题栏、底栏。
    /// 它们和结果两头的固定栏总对得上，拿来定位会把一帧摆到结果的开头或末尾。
    /// 两帧完全一样（没滚动），或两头加起来占了一半以上（剩下的太少）时不算。
    fn fixed_bars(&self, frame: &[u64]) -> (usize, usize) {
        let (top, bottom) = self.unchanged_edges(frame);
        if (top + bottom) * 2 >= frame.len() {
            return (0, 0);
        }
        (top, bottom)
    }

    /// 与上一帧同一位置完全相同的顶部、底部连续行数，不论多少；两帧完全一样时为 0。
    fn unchanged_edges(&self, frame: &[u64]) -> (usize, usize) {
        let last = &self.last_frame;
        if last.len() != frame.len() || last.as_slice() == frame {
            return (0, 0);
        }
        let top = frame.iter().zip(last).take_while(|(a, b)| a == b).count();
        let bottom = frame.iter().rev().zip(last.iter().rev()).take_while(|(a, b)| a == b).count();
        (top, bottom)
    }

    /// 当前拼接结果的 BGRA 字节数。
    pub fn byte_len(&self) -> usize {
        self.rows.len() * self.stride()
    }

    /// 把当前拼接结果按 BGRA 写进 `out`，其长度须为 `byte_len()`。
    pub fn export_into(&self, out: &mut [u8]) {
        assert_eq!(out.len(), self.byte_len(), "export buffer size mismatch");
        let mut offset = 0;
        for segment in &self.segments {
            out[offset..offset + segment.len()]
                .par_chunks_exact_mut(4)
                .zip(segment.par_chunks_exact(4))
                .for_each(|(dst, src)| {
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = src[3];
                });
            offset += segment.len();
        }
    }

    /// 当前拼接结果，BGRA。
    pub fn export_bgra(&self) -> Vec<u8> {
        let mut out = vec![0u8; self.byte_len()];
        self.export_into(&mut out);
        out
    }

    /// 去掉最新一帧顶边以上的内容，结果从这一帧开始；返回去掉的行数。
    pub fn crop_top(&mut self) -> usize {
        let cut = self.position.min(self.rows.len());
        self.drop_head(cut);
        self.position = 0;
        cut
    }

    /// 去掉最新一帧底边以下的内容，结果到这一帧为止；返回去掉的行数。
    pub fn crop_bottom(&mut self) -> usize {
        let len = self.rows.len();
        let keep = (self.position + self.frame_height as usize).min(len);
        self.truncate(keep);
        len - keep
    }

    /// 立即释放拼接结果占用的内存，会话回到未推入任何帧的状态。
    pub fn clear(&mut self) {
        self.segments = Vec::new();
        self.rows = RowHashes::default();
        self.position = 0;
        self.last_move = None;
        self.last_frame = Vec::new();
        self.placed_frame = Vec::new();
        self.settled_bars = None;
    }

    /// 行右侧不参与定位的宽度。
    fn ignored_right(&self) -> u32 {
        self.ignore_right_pixels.max(self.width / IGNORE_RIGHT_DIVISOR)
    }

    /// 帧里参与定位的行 [start, end)：避开顶部忽略区和固定栏。
    fn frame_range(&self, bars: (usize, usize)) -> (usize, usize) {
        let start = (self.ignore_top_pixels as usize).max(bars.0).min(self.frame_height as usize);
        (start, (self.frame_height as usize - bars.1).max(start))
    }

    /// 参与定位的列：去掉右侧忽略区。
    fn full_cols(&self) -> (usize, usize) {
        (0, effective_width(self.width, self.ignored_right()) as usize)
    }

    /// 帧在 `cols` 列上的行哈希。
    fn row_hashes(&self, frame: &[u8], cols: (usize, usize)) -> RowHashes {
        let (left, right) = (cols.0 as u32, cols.1 as u32);
        RowHashes {
            exact: compute_row_fingerprints_cols(frame, self.width, 0, self.frame_height, left, right),
            coarse: compute_row_hashes_cols(frame, self.width, 0, self.frame_height, left, right),
        }
    }

    /// 结果第 [lo, hi) 行在 `cols` 列上的行哈希。
    fn result_hashes(&self, lo: usize, hi: usize, cols: (usize, usize)) -> RowHashes {
        let (left, right) = (cols.0 as u32, cols.1 as u32);
        let mut hashes = RowHashes::default();
        let mut first = 0;
        for segment in &self.segments {
            let rows = segment.len() / self.stride();
            let (from, to) = (lo.max(first), hi.min(first + rows));
            if from < to {
                let (from, to) = ((from - first) as u32, (to - first) as u32);
                hashes.exact.extend(compute_row_fingerprints_cols(segment, self.width, from, to, left, right));
                hashes.coarse.extend(compute_row_hashes_cols(segment, self.width, from, to, left, right));
            }
            first += rows;
        }
        hashes
    }

    /// 帧里两侧有不跟着滚的侧栏时，去掉侧栏后参与比较的列；没有时为 None。
    /// 侧栏是两侧与最近接上的一帧完全相同、中间却变了的列，只去掉其中上下有起伏的：一色的列错开多少行都一样，留着无妨。
    /// 剩下的列不到三分之一时不算，那是原地变了一小块（闪烁的光标、播放的视频）。
    fn moving_columns(&self, frame: &[u8]) -> Option<(usize, usize)> {
        let last = &self.placed_frame;
        let (stride, end) = (self.stride(), self.full_cols().1);
        if last.len() != frame.len() {
            return None;
        }
        // 每行从左、从右数第一个变了的列
        let (left, right) = frame
            .par_chunks_exact(stride)
            .zip(last.par_chunks_exact(stride))
            .filter_map(|(a, b)| {
                let differs = |x: &usize| a[x * 4..x * 4 + 4] != b[x * 4..x * 4 + 4];
                let left = (0..end).find(differs)?;
                let right = (left..end).rev().find(differs).unwrap_or(left);
                Some((left, right + 1))
            })
            .reduce(|| (end, 0), |a, b| (a.0.min(b.0), a.1.max(b.1)));
        if left >= right {
            return None;
        }
        let varies = |x: usize| {
            let first = &frame[x * 4..x * 4 + 4];
            frame.chunks_exact(stride).any(|row| &row[x * 4..x * 4 + 4] != first)
        };
        let start = (0..left).rev().find(|&x| varies(x)).map_or(0, |x| x + 1);
        let stop = (right..end).find(|&x| varies(x)).unwrap_or(end);
        if start == 0 && stop == end || (stop - start) * 3 < end {
            return None;
        }
        Some((start, stop))
    }

    /// 截图的 alpha 无意义，统一置为不透明，与经 PIL 转 RGB 再编码的旧路径一致。
    fn bgra_to_rgba(&self, bgra: &[u8]) -> Result<Vec<u8>, StitchError> {
        let expected = self.stride() * self.frame_height as usize;
        if bgra.len() != expected {
            return Err(StitchError::InvalidFrame(format!(
                "expected {expected} bytes for a {}x{} BGRA frame, got {}",
                self.width,
                self.frame_height,
                bgra.len()
            )));
        }
        let mut out = vec![0u8; expected];
        out.par_chunks_exact_mut(4)
            .zip(bgra.par_chunks_exact(4))
            .for_each(|(dst, src)| {
                dst[0] = src[2];
                dst[1] = src[1];
                dst[2] = src[0];
                dst[3] = 255;
            });
        Ok(out)
    }

    /// 找出这一帧在结果里的位置：先按逐像素指纹找；渲染上有细微差别时指纹对不上，再按平均色哈希找，
    /// 但平均色哈希分不清几乎一样的行，只接受有能单独定位的行支撑的位置。都找不到就视为不重叠。
    fn locate(&self, query: &Query) -> Result<(Placement, HashKind), StitchError> {
        if let Some(p) = self.locate_by(HashKind::Exact, query) {
            return Ok((p, HashKind::Exact));
        }
        self.locate_by(HashKind::Coarse, query)
            .map(|p| (p, HashKind::Coarse))
            .ok_or(StitchError::NoOverlap)
    }

    /// 按一种行哈希找位置：先在上一帧附近找；附近没有站得住的位置（比如一下跳得很远，如 Home/End），再全图找。
    /// 按取舍顺序依次看候选，接受第一个有足够多能单独定位的行支撑的。逐像素指纹还接受不够可信、但匹配段占了这一帧
    /// 与结果重合部分一半以上的（见 `WEAK_UNIQUE_ROWS`）：重叠本来就短、条目完全重复、大片空白时只能这样定；
    /// 只零星对上一小段，多半是这一帧和已拼内容根本不重叠。平均色哈希分不清几乎一样的行，不这样凑合。
    fn locate_by(&self, kind: HashKind, query: &Query) -> Option<Placement> {
        let exact = kind == HashKind::Exact;
        let (result, offset) = (query.result.of(kind), query.result_start);
        let (hash_start, hash_end) = self.frame_range(query.bars);
        let img2_hashes = &query.frame_rows.of(kind)[hash_start..hash_end];
        let img1_len = self.height();
        let frame_counts = occurrences(img2_hashes);
        // 帧本身能定位的行就少（大片空白）、或重叠本来就短时，门槛随之降低
        let unique_in_frame = frame_counts.values().filter(|&&c| c == 1).count();
        let needed = CREDIBLE_UNIQUE_ROWS.min((unique_in_frame / 2).max(1));
        let near = window_around(self.position, self.frame_height as usize, img2_hashes.len(), img1_len);
        let search = |window| {
            let (start, end) = search_range(
                window,
                img1_len,
                self.frame_height as usize,
                query.ignore_img1_top_ratio,
                query.ignore_img1_bottom_ratio,
            );
            // 只有结果里的一段行哈希时在这一段里找
            let (start, end) = (start.max(offset), end.min(offset + result.len()));
            if start >= end {
                return None;
            }
            let local = &result[start - offset..end - offset];
            // 候选的起点换回结果和帧里的行号
            let candidates: Vec<Placement> = find_top_common_runs(local, img2_hashes, self.min_overlap_ratio, CANDIDATES)
                .into_iter()
                .map(|(i, j, len)| Placement { start_i: i as usize + start, start_j: j as usize + hash_start, len })
                .collect();
            let range_counts = occurrences(local);
            let acceptable = |p: &Placement| {
                let unique = (0..p.len)
                    .filter(|&k| {
                        range_counts[&result[p.start_i - offset + k]] == 1
                            && frame_counts[&img2_hashes[p.start_j - hash_start + k]] == 1
                    })
                    .count();
                // 平均色哈希撞得多，碰巧只出现一次的几行说明不了位置，门槛不随帧和段长放宽；只严格接受时也不放宽
                let enough = if exact && !query.strict { needed.min((p.len / 2).max(1)) } else { CREDIBLE_UNIQUE_ROWS };
                unique >= enough || exact && !query.strict && {
                    // 这一帧参与定位的行里落在结果之内的那部分
                    let top = p.top();
                    let first = (hash_start as isize).max(-top);
                    let last = (hash_end as isize).min(img1_len as isize - top);
                    let guess = p.len * 4 >= img2_hashes.len();
                    p.len * 2 >= (last - first).max(0) as usize && (unique >= WEAK_UNIQUE_ROWS || guess)
                }
            };
            let chosen = self.preference(&candidates, query.heading).into_iter().find(|p| acceptable(p));
            if query.debug {
                println!("  🔍 {kind:?}: 在结果 [{start}:{end}) 里找，候选 {candidates:?}，接受 {chosen:?}");
            }
            chosen
        };
        let whole = offset == 0 && result.len() == img1_len;
        search(near).or_else(|| if !whole || near == (0, img1_len) { None } else { search((0, img1_len)) })
    }

    /// 候选的取舍顺序：先按长度排位置挪向滚动方向那一边、且不比最长候选短五倍以上的，再按长度排其余的；
    /// 依次看，接受第一个站得住的。往下滚且上一帧贴着结果末尾时，就是挑能让结果变长的。
    /// 完全不知道方向（第一对帧又没有提示）时两个方向一样可能，只按长度排。
    fn preference(&self, candidates: &[Placement], heading: Option<Heading>) -> Vec<Placement> {
        let Some(longest) = candidates.first().map(|p| p.len) else {
            return Vec::new();
        };
        let position = self.position as isize;
        let (mut preferred, rest): (Vec<Placement>, Vec<Placement>) = candidates.iter().partition(|p| {
            let along = match heading {
                Some(Heading::Down) => p.top() >= position,
                Some(Heading::Up) => p.top() <= position,
                None => true,
            };
            along && longest <= p.len * 5
        });
        preferred.extend(rest);
        preferred
    }

    /// 帧里参与按像素比较的行：参与定位的行再去掉与上一帧相同的两头；没有可比的行时为 None。
    fn sample_frame(&self, query: &Query) -> Option<SampledFrame> {
        let (left, right) = query.cols;
        let bins = (right - left) / SIMILAR_BIN;
        let (start, end) = self.frame_range((query.bars.0.max(query.unchanged.0), query.bars.1.max(query.unchanged.1)));
        if bins == 0 || start == end {
            return None;
        }
        let stride = self.stride();
        let profiles: Vec<Vec<u32>> =
            (start..end).into_par_iter().map(|j| brightness_profile(&query.frame[j * stride + left * 4..(j + 1) * stride], bins)).collect();
        let medians = profiles.iter().map(|p| row_median(p)).collect();
        let flat = SIMILAR_FLAT * SIMILAR_BIN as u32 * 3;
        let rows = (start..end)
            .step_by((end - start).div_ceil(SIMILAR_SAMPLE_ROWS))
            .filter(|&j| {
                let profile = &profiles[j - start];
                profile.iter().max().unwrap_or(&0) - profile.iter().min().unwrap_or(&0) > flat
            })
            .collect();
        Some(SampledFrame { profiles, medians, rows, bins, left, start, end })
    }

    /// 结果第 [start, end) 行按 `frame` 的分法求的亮度分段。
    fn result_profiles(&self, start: usize, end: usize, frame: &SampledFrame) -> Vec<Vec<u32>> {
        self.result_rows(start, end).par_iter().map(|row| frame.profile(row)).collect()
    }

    /// 帧放在 `top` 时，重叠部分大都对得上：行哈希凑出的位置可能只靠一小段对上（随滚动错位的元素、大片空白），
    /// 整帧一比就露馅。没有可比的行时照旧信行哈希。
    fn looks_alike(&self, query: &Query, top: isize) -> bool {
        let Some(frame) = self.sample_frame(query) else {
            return true;
        };
        let lo = (top + frame.start as isize).clamp(0, self.height() as isize);
        let hi = (top + frame.end as isize).clamp(lo, self.height() as isize);
        let result = self.result_profiles(lo as usize, hi as usize, &frame);
        let similarity = frame.similarity(&result, lo, hi, top, 1);
        if query.debug {
            println!("  🔍 top={top} 与整个重叠部分比较 {similarity:?}");
        }
        similarity.is_none_or(|s| s.alike())
    }

    /// 行哈希要求逐行完全相同或平均色相同，同一内容换了渲染时都找不到：浏览器滚动途中会把部分文字从彩色抗锯齿
    /// 换成灰度，横向截图时一行是原图一整列，穿过每行文字，一处变了整行就对不上，而各列平均色又几乎一样。
    /// 这时在上一帧附近按行亮度逐段比较，取对上的行最多的位置；只接受大半行都对上、且两行以外别处都不像的。
    /// 整帧有轻微抖动时错开几行的位置也显得像，再逐段数对不上的段（`fit_confirmed` 说明什么时候信它）。
    fn locate_similar(&self, query: &Query, hash_top: Option<isize>) -> Option<Placement> {
        let len = self.height();
        let frame = self.sample_frame(query)?;
        let min_overlap = ((frame.end - frame.start) / 4).max(1) as isize;
        // 搜索窗口与行哈希的相同
        let (hash_start, hash_end) = self.frame_range(query.bars);
        let (lo, hi) = window_around(self.position, self.frame_height as usize, hash_end - hash_start, len);
        let result = self.result_profiles(lo, hi, &frame);
        let (lo, hi) = (lo as isize, hi as isize);
        let (first_top, last_top) = (lo - frame.end as isize + min_overlap, hi - frame.start as isize - min_overlap);
        // 贴着搜索范围边上的，真正的位置可能就在范围外（重叠太少没比），这里只是范围内最接近的
        let inside = |top: isize| top - first_top > 2 && last_top - top > 2;
        // 先按整行平均差找；它找不到可信的位置（多半是整帧有轻微抖动，错开几行的位置也显得像），再按分段比较找
        let scores: Vec<(isize, Similarity)> = (first_top..=last_top)
            .into_par_iter()
            .filter_map(|top| frame.similarity(&result, lo, hi, top, min_overlap).map(|s| (top, s)))
            .collect();
        let &(row_top, row_best) = scores.iter().max_by(|a, b| a.1.matched.cmp(&b.1.matched).then(b.1.mean.total_cmp(&a.1.mean)))?;
        let row_rival = has_rival(&scores, row_top, &row_best, hash_top);
        let row_accepted = row_best.plausible() && inside(row_top) && !row_rival;
        if query.debug {
            println!("  🔍 Similar: 在结果 [{lo}:{hi}) 里找，最好 top={row_top} {row_best:?}，在范围内 {}，另有相像处 {row_rival}，接受 {row_accepted}", inside(row_top));
        }
        let (top, accepted) = if row_accepted {
            (row_top, true)
        } else {
            let medians: Vec<u32> = result.iter().map(|p| row_median(p)).collect();
            // 取样的行里每段和最近接上的那一帧同一位置相比是否变了
            let placed: Vec<Vec<u32>> =
                self.placed_frame.par_chunks_exact(self.stride()).map(|row| frame.profile(row)).collect();
            let diff = (FIT_DIFF * (SIMILAR_BIN * 3) as f32) as u32;
            let mut changed = vec![Vec::new(); frame.end - frame.start];
            for &j in &frame.rows {
                let a = &frame.profiles[j - frame.start];
                changed[j - frame.start] = match placed.get(j) {
                    Some(b) => a.iter().zip(b).map(|(x, y)| x.abs_diff(*y) > diff).collect(),
                    None => vec![true; a.len()],
                };
            }
            // 和那一帧比哪儿都没变就是没滚动：重叠部分里有一块是别的帧接上的、和这一帧对不上时，各处都比不出可信的位置。
            // 那一帧错开一个周期也像这一帧（内容在一帧之内就重复）时不算，滚过整数个周期也会看着没变
            if !frame.rows.is_empty() && changed.iter().flatten().all(|&c| !c) {
                let medians: Vec<u32> = placed.iter().map(|p| row_median(p)).collect();
                let everywhere = vec![vec![true; frame.bins]; frame.end - frame.start];
                let h = placed.len() as isize;
                let echoes: Vec<(isize, Fit)> = (-h..=h)
                    .into_par_iter()
                    .filter_map(|s| frame.fit(&placed, &medians, &everywhere, 0, h, s, min_overlap).map(|f| (s, f)))
                    .collect();
                let unshifted = echoes.iter().find(|e| e.0 == 0).map(|e| e.1);
                let periodic = unshifted.is_none_or(|f| !f.usable() || has_rival_fit(&echoes, 0, &f, None));
                if query.debug {
                    println!("  🔍 Fit: 和上一次接上的帧相比没变，内容重复 {periodic}");
                }
                if !periodic {
                    return Some(self.placement_at(&frame, self.position as isize));
                }
            }
            let fits: Vec<(isize, Fit)> = (first_top..=last_top)
                .into_par_iter()
                .filter_map(|top| frame.fit(&result, &medians, &changed, lo, hi, top, min_overlap).map(|f| (top, f)))
                .collect();
            // 帧里有内容、又变了的段
            let ink = (FIT_INK * (SIMILAR_BIN * 3) as f32) as u32;
            let moved: u32 = frame
                .rows
                .iter()
                .map(|&j| {
                    let (profile, floor) = (&frame.profiles[j - frame.start], frame.medians[j - frame.start]);
                    profile.iter().zip(&changed[j - frame.start]).filter(|&(x, &c)| c && x.abs_diff(floor) > ink).count() as u32
                })
                .sum();
            let &(top, best) = fits
                .iter()
                .filter(|s| s.1.usable())
                .min_by(|a, b| a.1.score().total_cmp(&b.1.score()).then(b.1.informative.cmp(&a.1.informative)))?;
            let rival = has_rival_fit(&fits, top, &best, hash_top);
            let second = fits.iter().filter(|s| (s.0 - top).abs() > 2 && s.1.usable()).map(|s| s.1.score()).fold(f32::MAX, f32::min);
            let holds = fit_holds(&best, second, moved);
            let confirmed = fit_confirmed(top, &best, second, row_top, &row_best);
            let accepted = holds && confirmed && inside(top) && !rival;
            if query.debug {
                println!("  🔍 Fit: 最好 top={top} {best:?} 比例 {:.3}，次好 {second:.3}，帧里有内容又变了的段 {moved}，站得住 {holds}，有印证 {confirmed}，另有相像处 {rival}，接受 {accepted}", best.score());
            }
            (top, accepted)
        };
        if !accepted {
            return None;
        }
        Some(self.placement_at(&frame, top))
    }

    /// 帧放在 `top` 时与整个结果的重叠，接缝由 commit 判断。
    fn placement_at(&self, frame: &SampledFrame, top: isize) -> Placement {
        let first = (frame.start as isize).max(-top);
        let last = (frame.end as isize).min(self.height() as isize - top);
        Placement { start_i: (top + first) as usize, start_j: first as usize, len: (last - first).max(0) as usize }
    }

    /// 结果第 [start, end) 行的像素。
    fn result_rows(&self, start: usize, end: usize) -> Vec<&[u8]> {
        let stride = self.stride();
        self.segments
            .iter()
            .flat_map(|segment| segment.chunks_exact(stride))
            .skip(start)
            .take(end.saturating_sub(start))
            .collect()
    }

    /// 帧伸出结果开头或末尾，就在那一头接上，顺带替换掉新帧也覆盖到的旧标题栏、旧底栏。
    /// 落在已拼内容之内（回滚、没滚动）只记位置；正好贴着结果一头且那一头对不上时，按同样的规则换成新帧的，
    /// 停下后才加载出来的内容只能这样补上。`kind` 是找到这个位置所用的行哈希。
    fn commit(&mut self, placement: Placement, kind: HashKind, frame: &[u8], frame_rows: &RowHashes) -> PushOutcome {
        let len = self.height();
        let frame_height = self.frame_height as usize;
        let top = placement.top();
        let previous = self.position as isize;
        if top != previous {
            self.last_move = Some(if top > previous { Heading::Down } else { Heading::Up });
        }
        if top < 0 {
            // 开头对得上时只接上新露出的部分；对不上的多半是旧的标题栏，换成新帧的
            let (cut, rows) = if self.edge_holds(kind, frame_rows, top, false) {
                (0, (-top) as usize)
            } else if let Some(from) = self.agreement_from_edge(kind, frame_rows, top, false) {
                (from, (from as isize - top) as usize)
            } else {
                (placement.start_i, placement.start_j)
            };
            self.prepend(cut, rows, frame, frame_rows);
            self.position = 0;
            PushOutcome { head_cut: cut, head_rows: rows, keep: self.height(), skip: frame_height, top: 0 }
        } else if top as usize + frame_height > len {
            // 末尾对得上时只接上新露出的部分；对不上的多半是旧的底栏，换成新帧的
            let (keep, skip) = if self.edge_holds(kind, frame_rows, top, true) {
                (len, len - top as usize)
            } else if let Some(to) = self.agreement_from_edge(kind, frame_rows, top, true) {
                (to, (to as isize - top) as usize)
            } else {
                (placement.start_i + placement.len, placement.start_j + placement.len)
            };
            self.apply(keep, skip, frame, frame_rows);
            self.position = top as usize;
            PushOutcome { head_cut: 0, head_rows: 0, keep, skip, top: self.position }
        } else {
            self.position = top as usize;
            let at_end = top as usize + frame_height == len;
            let at_start = top == 0;
            // 两头都贴着（结果只有一屏）时看最近往哪边滚，那边才是刚露出、可能还没加载完的
            let end = at_end && !(at_start && self.last_move == Some(Heading::Up));
            if end && !self.edge_holds(kind, frame_rows, top, true) {
                if let Some(to) = self.agreement_from_edge(kind, frame_rows, top, true) {
                    let skip = to - top as usize;
                    self.apply(to, skip, frame, frame_rows);
                    return PushOutcome { head_cut: 0, head_rows: 0, keep: to, skip, top: self.position };
                }
            } else if at_start && !end && !self.edge_holds(kind, frame_rows, 0, false) {
                if let Some(from) = self.agreement_from_edge(kind, frame_rows, 0, false) {
                    self.prepend(from, from, frame, frame_rows);
                    return PushOutcome { head_cut: from, head_rows: from, keep: len, skip: frame_height, top: 0 };
                }
            }
            PushOutcome { head_cut: 0, head_rows: 0, keep: len, skip: frame_height, top: self.position }
        }
    }

    /// 帧放在 `top` 处时，结果的末尾（`at_end`）或开头是否连续一段与帧对得上、且不是一片纯色。
    fn edge_holds(&self, kind: HashKind, frame_rows: &RowHashes, top: isize, at_end: bool) -> bool {
        let hashes = self.rows.of(kind);
        let frame_hashes = frame_rows.of(kind);
        let len = hashes.len() as isize;
        let height = frame_hashes.len() as isize;
        let mut count = 0isize;
        loop {
            let row = if at_end { len - 1 - count } else { count };
            let frame_row = row - top;
            if row < 0 || row >= len || frame_row < 0 || frame_row >= height
                || hashes[row as usize] != frame_hashes[frame_row as usize]
            {
                break;
            }
            count += 1;
        }
        let count = count as usize;
        if count < EDGE_MATCH_ROWS {
            return false;
        }
        let len = len as usize;
        let rows = if at_end { &hashes[len - count..] } else { &hashes[..count] };
        distinct_rows(rows) >= EDGE_DISTINCT_ROWS
    }

    /// 结果这一头与帧对不上时，从这一头往里找第一段按 `edge_holds` 的标准对得上的行，在那里接：
    /// 跳过的是旧固定栏，而悬停高亮这类局部差别若把匹配段截成两截，接缝不会落到它的另一侧。
    /// 返回接缝在结果里的行号（开头为那段的起点，末尾为终点），找不到返回 None。
    fn agreement_from_edge(&self, kind: HashKind, frame_rows: &RowHashes, top: isize, at_end: bool) -> Option<usize> {
        let hashes = self.rows.of(kind);
        let frame_hashes = frame_rows.of(kind);
        let window = EDGE_MATCH_ROWS as isize;
        let lo = top.max(0);
        let hi = (top + frame_hashes.len() as isize).min(hashes.len() as isize);
        let holds = |from: isize| {
            (from..from + window).all(|row| hashes[row as usize] == frame_hashes[(row - top) as usize])
                && distinct_rows(&hashes[from as usize..(from + window) as usize]) >= EDGE_DISTINCT_ROWS
        };
        if at_end {
            (lo..=hi - window).rev().find(|&from| holds(from)).map(|from| (from + window) as usize)
        } else {
            (lo..=hi - window).find(|&from| holds(from)).map(|from| from as usize)
        }
    }

    /// 去掉结果顶部 `cut` 行，再把帧的前 `rows` 行接在最前面。
    fn prepend(&mut self, cut: usize, rows: usize, frame: &[u8], frame_rows: &RowHashes) {
        self.drop_head(cut);
        if rows > 0 {
            self.segments.insert(0, frame[..rows * self.stride()].to_vec());
        }
        self.rows.prepend(frame_rows, rows);
    }

    /// 结果截到 `keep` 行，再接上帧从 `skip` 行开始的部分。
    fn apply(&mut self, keep: usize, skip: usize, frame: &[u8], frame_rows: &RowHashes) {
        self.truncate(keep);
        if skip < frame_rows.len() {
            self.segments.push(frame[skip * self.stride()..].to_vec());
            self.rows.append(frame_rows, skip);
        }
    }

    /// 去掉结果顶部 `cut` 行。
    fn drop_head(&mut self, cut: usize) {
        let stride = self.stride();
        let mut remaining = cut;
        while remaining > 0 {
            let first_rows = self.segments[0].len() / stride;
            if first_rows <= remaining {
                self.segments.remove(0);
                remaining -= first_rows;
            } else {
                self.segments[0].drain(..remaining * stride);
                remaining = 0;
            }
        }
        self.rows.drop_head(cut);
    }

    /// 结果截到 `keep` 行。
    fn truncate(&mut self, keep: usize) {
        let stride = self.stride();
        let mut rows = self.rows.len();
        while let Some(last) = self.segments.last_mut() {
            let last_rows = last.len() / stride;
            if rows - last_rows >= keep {
                rows -= last_rows;
                self.segments.pop();
            } else {
                last.truncate((keep - (rows - last_rows)) * stride);
                break;
            }
        }
        self.rows.truncate(keep);
    }
}

/// 上一帧附近的搜索窗口：上一帧下沿往上两个 img2 高度、往下一个 img2 高度。
/// 正常往下滚时上一帧贴着结果末尾，窗口就是结果最后两个 img2 高度。
fn window_around(position: usize, frame_height: usize, img2_len: usize, img1_len: usize) -> (usize, usize) {
    let bottom = (position + frame_height).min(img1_len);
    (bottom.saturating_sub(img2_len * 2), (bottom + img2_len).min(img1_len))
}

/// 结果（img1，共 `img1_len` 行）中参与匹配的行区间 [start, end)：取 `window`，再避开固定标题栏。`frame_height` 是帧高。
fn search_range(
    window: (usize, usize),
    img1_len: usize,
    frame_height: usize,
    ignore_img1_top_ratio: f32,
    ignore_img1_bottom_ratio: f32,
) -> (usize, usize) {
    let mut search_start = window.0;
    let mut search_end = window.1.min(img1_len);

    // 固定标题栏只在 img1 最顶部（第一帧，下滑正常态）或最底部（最后一帧，上滑翻转态），
    // 所以两头都按帧高的比例避开。按 img1 总长算的话，拼得越长忽略越多，
    // 底部会切掉紧贴末尾的重叠区，顶部会让回滚到开头时找不到位置。
    let bar = frame_height.min(img1_len) as f32;
    if ignore_img1_top_ratio > 0.0 {
        search_start = search_start.max((bar * ignore_img1_top_ratio) as usize);
    }
    if ignore_img1_bottom_ratio > 0.0 {
        let bottom_ignore = (bar * ignore_img1_bottom_ratio) as usize;
        search_end = search_end.min(img1_len.saturating_sub(bottom_ignore));
    }
    // 防御：忽略过度导致区间反转时，回退到至少保留 1 行
    if search_start >= search_end {
        search_start = search_end.saturating_sub(1);
    }
    (search_start, search_end)
}

#[cfg(test)]
mod tests {
    use super::*;
    use image::{Rgba, RgbaImage};

    const W: u32 = 120;
    const H: u32 = 90;

    fn mix(a: u32, b: u32) -> u32 {
        let mut h = a.wrapping_mul(0x9E37_79B1) ^ b.wrapping_mul(0x85EB_CA77);
        h ^= h >> 15;
        h = h.wrapping_mul(0xC2B2_AE3D);
        h ^ (h >> 13)
    }

    /// 白底上分布着文字块的长页面，段落之间留白，便于产生重复的行哈希。
    fn page(height: u32) -> RgbaImage {
        RgbaImage::from_fn(W, height, |x, y| {
            let line = y / 6;
            let ink = line % 7 < 5 && mix(line, 1) % 4 != 0 && y % 6 < 4 && mix(line * 8 + y % 6, x / 3) % 3 == 0;
            if ink { Rgba([20, 40, 60, 255]) } else { Rgba([250, 250, 250, 255]) }
        })
    }

    /// 每行颜色都不同且不成周期的页面，远距离定位不会被重复图案干扰。
    fn distinct_rows_page(height: u32) -> RgbaImage {
        RgbaImage::from_fn(W, height, |x, y| {
            let shade = |k: u32| (mix(y, k) & 0xFF) as u8 ^ (x / 40) as u8;
            Rgba([shade(7), shade(13), shade(29), 255])
        })
    }

    /// 每 `period` 行重复一次的页面（如一列相同的条目），好几个位置都对得上，只能靠方向取舍。
    fn repeating_page(height: u32, period: u32) -> RgbaImage {
        let block = distinct_rows_page(period);
        RgbaImage::from_fn(W, height, |x, y| *block.get_pixel(x, y % period))
    }

    fn frame(page: &RgbaImage, top: u32) -> RgbaImage {
        image::imageops::crop_imm(page, 0, top, W, H).to_image()
    }

    fn region(page: &RgbaImage, from: u32, to: u32) -> RgbaImage {
        image::imageops::crop_imm(page, 0, from, W, to - from).to_image()
    }

    fn to_bgra(img: &RgbaImage) -> Vec<u8> {
        img.as_raw().chunks_exact(4).flat_map(|p| [p[2], p[1], p[0], p[3]]).collect()
    }

    fn session() -> StitchSession {
        StitchSession::new(W, H, 20, 0, 0.01).unwrap()
    }

    fn exported(s: &StitchSession) -> RgbaImage {
        let rgba: Vec<u8> = s.export_bgra().chunks_exact(4).flat_map(|p| [p[2], p[1], p[0], p[3]]).collect();
        RgbaImage::from_raw(s.width(), s.height() as u32, rgba).unwrap()
    }

    const BAR: u32 = 12;

    fn paint_bar(img: &mut RgbaImage, from: u32) {
        for y in from..from + BAR {
            for x in 0..W {
                img.put_pixel(x, y, if x % 17 < 9 { Rgba([30, 60, 140, 255]) } else { Rgba([220, 220, 220, 255]) });
            }
        }
    }

    /// 盖住顶部的固定标题栏。
    fn header(img: &mut RgbaImage) {
        paint_bar(img, 0);
    }

    /// 盖住底部的固定底栏。
    fn footer(img: &mut RgbaImage) {
        let height = img.height();
        paint_bar(img, height - BAR);
    }

    /// 按真实滚动推入：方向取自相邻两帧的先后，检查每帧的位置和结果覆盖的范围。
    fn push_and_track(p: &RgbaImage, tops: &[u32]) -> StitchSession {
        push_and_track_with(p, tops, |_| {})
    }

    /// 同 `push_and_track`，每帧都由 `bars` 盖上固定栏；结果里固定栏只该在最外侧留一份。
    fn push_and_track_with(p: &RgbaImage, tops: &[u32], bars: impl Fn(&mut RgbaImage)) -> StitchSession {
        let mut s = session();
        let (mut lo, mut hi) = (tops[0], tops[0]);
        for (k, &t) in tops.iter().enumerate() {
            let heading = match k.checked_sub(1).map(|i| tops[i]) {
                Some(prev) if t > prev => Some(Heading::Down),
                Some(prev) if t < prev => Some(Heading::Up),
                _ => None,
            };
            // 往上长的那一头就是顶部，忽略得少一些，免得切掉本来就不长的重叠（与调用方的取法一致）
            let top_ratio = if heading == Some(Heading::Up) { 0.05 } else { 0.15 };
            let mut f = frame(p, t);
            bars(&mut f);
            let outcome = s.push_bgra(&to_bgra(&f), heading, top_ratio, 0.0, false).unwrap();
            lo = lo.min(t);
            hi = hi.max(t);
            assert_eq!(outcome.top, (t - lo) as usize, "frame at {t}");
            assert_eq!(s.height(), (hi - lo + H) as usize, "after frame at {t}");
        }
        let mut expected = region(p, lo, hi + H);
        bars(&mut expected);
        assert_eq!(exported(&s), expected);
        s
    }

    #[test]
    fn small_overlaps_are_found_and_a_gap_is_reported() {
        // 重叠只有十来行、大半是空白也要接对；600 之后一下滚过了一整屏，之后的帧都接不上，结果停在那里
        let p = page(900);
        let tops = [0, 37, 81, 81, 150, 204, 260, 311, 390, 455, 520, 600, 690, 760, 810];
        let mut s = session();
        for &t in &tops {
            let outcome = s.push_bgra(&to_bgra(&frame(&p, t)), None, 0.15, 0.0, false);
            if t <= 600 {
                assert_eq!(outcome.map(|o| o.top), Ok(t as usize), "frame at {t}");
            } else {
                assert_eq!(outcome, Err(StitchError::NoOverlap), "frame at {t}");
            }
        }
        assert_eq!(exported(&s), region(&p, 0, 690));
    }

    #[test]
    fn a_fixed_footer_stays_at_the_end() {
        // 每帧底部同一条底栏：长图末尾的旧底栏要被截掉，走分段截断
        let p = page(900);
        let tops: Vec<u32> = (0..18).map(|k| k * 40).collect();
        let s = push_and_track_with(&p, &tops, footer);
        assert!(s.height() > (H * 3) as usize);
    }

    const LW: u32 = 400;

    /// 条目只差几个数字的列表（文件列表、表格）：每 20 行一个条目。中间 6 行是各条目不同的数字，
    /// 墨点一样多、只是位置不同，整行平均色都相同；上下各 4 行是各条目都一样的部分（文件名前缀的笔画）。
    fn listing(height: u32) -> RgbaImage {
        RgbaImage::from_fn(LW, height, |x, y| {
            let row = y % 20;
            let ink = match row {
                2..=5 | 12..=15 => mix(row, x / 5) % 4 == 0,
                6..=11 => (20..260).contains(&x) && {
                    let value = y / 20 * 6 + row - 6;
                    let offset = (x - 20) % 20;
                    if value >> ((x - 20) / 20) & 1 == 1 { offset < 3 } else { (10..13).contains(&offset) }
                },
                _ => false,
            };
            if ink { Rgba([30, 30, 30, 255]) } else { Rgba([250, 250, 250, 255]) }
        })
    }

    /// 截一帧列表。截图区比滚动条宽出一截：滚动条离右边缘 24~30 像素，滑块随位置移动。
    fn listing_frame(page: &RgbaImage, top: u32) -> RgbaImage {
        let mut f = image::imageops::crop_imm(page, 0, top, LW, H).to_image();
        scrollbar(&mut f, top * (H - 30) / (page.height() - H));
        f
    }

    fn scrollbar(f: &mut RgbaImage, thumb: u32) {
        for y in 0..H {
            for x in LW - 30..LW - 24 {
                let on_thumb = (thumb..thumb + 30).contains(&y);
                f.put_pixel(x, y, if on_thumb { Rgba([120, 120, 120, 255]) } else { Rgba([235, 235, 235, 255]) });
            }
        }
    }

    #[test]
    fn a_scrollbar_near_the_right_edge_is_ignored() {
        // 内容相同、只有滑块位置不同的两帧，两种行哈希都一样
        let p = listing(1400);
        let s = StitchSession::new(LW, H, 20, 0, 0.01).unwrap();
        let shot = |thumb| {
            let mut f = image::imageops::crop_imm(&p, 0, 200, LW, H).to_image();
            scrollbar(&mut f, thumb);
            s.row_hashes(f.as_raw(), s.full_cols())
        };
        let (a, b) = (shot(0), shot(50));
        assert_eq!(a.exact, b.exact);
        assert_eq!(a.coarse, b.coarse);
    }

    /// 底部的固定横幅，每行图案不同（带文字的横幅）。
    fn banner(img: &mut RgbaImage) {
        let (width, height) = img.dimensions();
        for y in height - BAR..height {
            for x in 0..width {
                let ink = mix(y + BAR - height, x / 4) % 3 == 0;
                img.put_pixel(x, y, if ink { Rgba([90, 60, 10, 255]) } else { Rgba([255, 243, 205, 255]) });
            }
        }
    }

    fn heading_between(previous: Option<u32>, t: u32) -> Option<Heading> {
        match previous {
            Some(prev) if t > prev => Some(Heading::Down),
            Some(prev) if t < prev => Some(Heading::Up),
            _ => None,
        }
    }

    fn top_ratio(heading: Option<Heading>) -> f32 {
        if heading == Some(Heading::Up) { 0.05 } else { 0.15 }
    }

    #[test]
    fn near_identical_rows_are_told_apart() {
        let p = listing(1400);
        let tops = [0u32, 40, 80, 120, 80, 40, 80, 120, 160, 200, 240, 200, 280];
        let mut s = StitchSession::new(LW, H, 20, 0, 0.01).unwrap();
        for (k, &t) in tops.iter().enumerate() {
            let heading = heading_between(k.checked_sub(1).map(|i| tops[i]), t);
            let outcome = s.push_bgra(&to_bgra(&listing_frame(&p, t)), heading, top_ratio(heading), 0.0, false);
            assert_eq!(outcome.map(|o| o.top), Ok(t as usize), "frame at {t}");
        }
        // 滚动条那一条每帧都不一样，比较时去掉
        let without_scrollbar = |img: &RgbaImage| image::imageops::crop_imm(img, 0, 0, LW - 40, img.height()).to_image();
        let expected = image::imageops::crop_imm(&p, 0, 0, LW, 280 + H).to_image();
        assert_eq!(without_scrollbar(&exported(&s)), without_scrollbar(&expected));
    }

    #[test]
    fn a_frame_that_overlaps_nothing_is_reported_not_forced_in() {
        // 一下滚过了一整屏：几乎一样的条目贴着结果末尾能对上一小段，底部有固定横幅时横幅也对得上，
        // 但这一帧不该接，结果保持不变
        let p = listing(1400);
        for with_banner in [false, true] {
            let shot = |t| {
                let mut f = listing_frame(&p, t);
                if with_banner {
                    banner(&mut f);
                }
                f
            };
            for jump in [190, 220, 260, 300, 340] {
                let mut s = StitchSession::new(LW, H, 20, 0, 0.01).unwrap();
                for t in [0, 40, 80] {
                    let heading = if t == 0 { None } else { Some(Heading::Down) };
                    s.push_bgra(&to_bgra(&shot(t)), heading, 0.15, 0.0, false).unwrap();
                }
                let before = exported(&s);
                let outcome = s.push_bgra(&to_bgra(&shot(jump)), Some(Heading::Down), 0.15, 0.0, false);
                assert_eq!(outcome, Err(StitchError::NoOverlap), "jump to {jump}, banner {with_banner}");
                assert_eq!(exported(&s), before);
            }
        }
    }

    #[test]
    fn scrolling_back_after_a_gap_joins_again() {
        // 接不上之后往回滚：这一帧之前滚轮是往上的，但相对已拼内容它还在下面。回到还不重叠的地方继续报接不上，
        // 回到和结果末尾重叠的地方就接回去，之后照常往下接
        let p = listing(1400);
        for with_banner in [false, true] {
            let shot = |t| {
                let mut f = listing_frame(&p, t);
                if with_banner {
                    banner(&mut f);
                }
                f
            };
            for back in [140, 120] {
                let mut s = StitchSession::new(LW, H, 20, 0, 0.01).unwrap();
                for t in [0, 40, 80] {
                    let heading = if t == 0 { None } else { Some(Heading::Down) };
                    s.push_bgra(&to_bgra(&shot(t)), heading, 0.15, 0.0, false).unwrap();
                }
                for (t, heading) in [(300, Heading::Down), (250, Heading::Up), (200, Heading::Up)] {
                    let outcome = s.push_bgra(&to_bgra(&shot(t)), Some(heading), top_ratio(Some(heading)), 0.0, false);
                    assert_eq!(outcome, Err(StitchError::NoOverlap), "frame at {t}, banner {with_banner}");
                }
                let outcome = s.push_bgra(&to_bgra(&shot(back)), Some(Heading::Up), 0.05, 0.0, false);
                assert_eq!(outcome.map(|o| o.top), Ok(back as usize), "back to {back}, banner {with_banner}");
                for t in (1..=5).map(|k| back + k * 40) {
                    let outcome = s.push_bgra(&to_bgra(&shot(t)), Some(Heading::Down), 0.15, 0.0, false);
                    assert_eq!(outcome.map(|o| o.top), Ok(t as usize), "frame at {t}, banner {with_banner}");
                }
                assert_eq!(s.height(), (back + 200 + H) as usize);
            }
        }
    }

    #[test]
    fn blank_lines_do_not_bridge_a_gap() {
        // 段落之间有空白的页面：一下滚过头之后，新帧开头的空白和结果末尾的空白也对得上，但不能当成重叠；
        // 往回滚的帧要么接对，要么接着报接不上，重叠够长时一定接回去
        for (height, start) in [(1700, 300), (2000, 420), (2000, 600), (2000, 777), (1700, 151)] {
            let p = page(height);
            for flick in [150u32, 200, 260] {
                for back in [20u32, 50, 80, 110, 130] {
                    let tops = [start, start + 40, start + 80];
                    let mut s = session();
                    for (k, &t) in tops.iter().enumerate() {
                        let heading = heading_between(k.checked_sub(1).map(|i| tops[i]), t);
                        s.push_bgra(&to_bgra(&frame(&p, t)), heading, top_ratio(heading), 0.0, false).unwrap();
                    }
                    let gap = start + 80 + flick;
                    let outcome = s.push_bgra(&to_bgra(&frame(&p, gap)), Some(Heading::Down), 0.15, 0.0, false);
                    assert_eq!(outcome, Err(StitchError::NoOverlap), "start {start}, frame at {gap}");
                    let t = gap - back;
                    let top = s.push_bgra(&to_bgra(&frame(&p, t)), Some(Heading::Up), 0.05, 0.0, false).map(|o| o.top);
                    let overlap = (start + 80 + H) as i64 - t as i64;
                    let case = format!("start {start}, back to {t}, overlap {overlap}: {top:?}");
                    if overlap <= 0 {
                        assert_eq!(top, Err(StitchError::NoOverlap), "{case}");
                    } else if overlap >= 40 {
                        assert_eq!(top, Ok((t - start) as usize), "{case}");
                    } else {
                        assert!(top.is_err() || top == Ok((t - start) as usize), "{case}");
                    }
                }
            }
        }
    }

    #[test]
    fn slight_rendering_differences_fall_back_to_the_average_colour() {
        // 同一行在不同帧里像素值差一点（比如按小数像素位移渲染的抗锯齿），逐像素指纹处处对不上
        let p = distinct_rows_page(900);
        let tops = [0u32, 50, 100, 150, 100, 150, 200, 250];
        let mut s = session();
        for (k, &t) in tops.iter().enumerate() {
            let mut f = frame(&p, t);
            for (x, y, px) in f.enumerate_pixels_mut() {
                px.0[1] ^= (mix(x + y * W, k as u32) & 1) as u8;
            }
            let heading = heading_between(k.checked_sub(1).map(|i| tops[i]), t);
            let outcome = s.push_bgra(&to_bgra(&f), heading, top_ratio(heading), 0.0, false);
            assert_eq!(outcome.map(|o| o.top), Ok(t as usize), "frame at {t}");
        }
        assert_eq!(s.height(), (250 + H) as usize);
    }

    /// 每行墨点一样多、只是位置不同的页面，像横向截图里一列列文字：整行平均色几乎都一样。
    /// `smooth` 时换一种抗锯齿渲染，墨点和右侧的半透明边换成灰色，亮度相近、像素值处处不同。
    fn even_ink_page(height: u32, smooth: bool) -> RgbaImage {
        let ink_at = |y: u32| {
            let mut xs: Vec<u32> = (0..W - 20).collect();
            xs.sort_by_key(|&x| mix(y, x));
            xs.truncate(25);
            xs
        };
        let rows: Vec<Vec<u32>> = (0..height).map(ink_at).collect();
        RgbaImage::from_fn(W, height, |x, y| {
            let ink = |x: u32| rows[y as usize].contains(&x);
            match (ink(x), x > 0 && ink(x - 1), smooth) {
                (true, _, false) => Rgba([30, 50, 90, 255]),
                (true, _, true) => Rgba([55, 55, 55, 255]),
                (false, true, false) => Rgba([240, 225, 210, 255]),
                (false, true, true) => Rgba([228, 228, 228, 255]),
                _ => Rgba([250, 250, 250, 255]),
            }
        })
    }

    #[test]
    fn a_change_of_antialiasing_keeps_joining() {
        // 浏览器滚动途中把文字换成灰度抗锯齿：之后的帧与已拼内容逐像素指纹处处对不上，平均色哈希也定不了位置，
        // 按像素相近仍要接对，往回滚也能定位；一下滚过头、不再重叠的帧照样报接不上
        let (sharp, smooth) = (even_ink_page(450, false), even_ink_page(450, true));
        let tops = [0u32, 30, 60, 90, 120, 150, 180, 150, 210];
        let mut s = session();
        for (k, &t) in tops.iter().enumerate() {
            let f = frame(if k < 3 { &sharp } else { &smooth }, t);
            let outcome = s.push_bgra(&to_bgra(&f), None, 0.0, 0.0, false);
            assert_eq!(outcome.map(|o| o.top), Ok(t as usize), "frame at {t}");
        }
        let gap = s.push_bgra(&to_bgra(&frame(&smooth, 340)), None, 0.0, 0.0, false);
        assert_eq!(gap, Err(StitchError::NoOverlap));
        let result = exported(&s);
        assert_eq!(result.height(), 210 + H);
        for y in 0..result.height() {
            let row = region(&result, y, y + 1);
            assert!(row == region(&sharp, y, y + 1) || row == region(&smooth, y, y + 1), "row {y}");
        }
    }

    #[test]
    fn a_change_of_antialiasing_does_not_join_a_lookalike() {
        // 每 120 行重复一次的内容，换了抗锯齿后行哈希找不到：新帧只与结果末尾重叠 30 行，往前 120 行处整帧都像它。
        // 接到真位置或报接不上都行，不能接到那个像的地方
        let block = |smooth| even_ink_page(120, smooth);
        let repeating = |smooth: bool| {
            let b = block(smooth);
            RgbaImage::from_fn(W, 600, move |x, y| *b.get_pixel(x, y % 120))
        };
        let (sharp, smooth) = (repeating(false), repeating(true));
        let mut s = session();
        for t in [0u32, 40, 80, 110] {
            s.push_bgra(&to_bgra(&frame(&sharp, t)), None, 0.0, 0.0, false).unwrap();
        }
        let outcome = s.push_bgra(&to_bgra(&frame(&smooth, 170)), None, 0.0, 0.0, false).map(|o| o.top);
        assert!(matches!(outcome, Ok(170) | Err(StitchError::NoOverlap)), "{outcome:?}");
    }

    #[test]
    fn a_change_of_antialiasing_between_sparse_lines_keeps_joining() {
        // 文字行之间大片空白：空白行处处对得上，要是也算数，每隔一个行距都「像」，换了抗锯齿后就定不了位置
        let spaced = |smooth| {
            let ink = even_ink_page(450, smooth);
            RgbaImage::from_fn(W, 450, move |x, y| if y % 30 < 7 { *ink.get_pixel(x, y) } else { Rgba([250, 250, 250, 255]) })
        };
        let (sharp, smooth) = (spaced(false), spaced(true));
        let mut s = session();
        for (k, t) in [0u32, 30, 60, 90, 120, 150].into_iter().enumerate() {
            let f = frame(if k < 2 { &sharp } else { &smooth }, t);
            assert_eq!(s.push_bgra(&to_bgra(&f), None, 0.0, 0.0, false).map(|o| o.top), Ok(t as usize), "frame at {t}");
        }
    }

    /// 一行行的字，每 22 行一行，字是一排竖笔画（高 10 行）加一道横笔画：错开几行时竖笔画还能对上一大半的行，
    /// 整体却差得远。
    fn stroked_page(height: u32) -> RgbaImage {
        RgbaImage::from_fn(W, height, |x, y| {
            let (line, row) = (y / 22, y % 22);
            let stroke = (4..14).contains(&row) && (0..9).any(|k| mix(line, k) % (W - 20) == x);
            let from = mix(line, 51) % 40;
            let bar = row == 4 + mix(line, 50) % 10 && (from..from + 50).contains(&x);
            if stroke || bar { Rgba([30, 40, 70, 255]) } else { Rgba([250, 250, 250, 255]) }
        })
    }

    #[test]
    fn noise_in_text_does_not_stop_the_pixel_search_at_a_nearby_offset() {
        // 新帧每个像素都差一点（颜色管理、抖动）：指纹处处对不上，平均色也定不了位置，只能按像素找。
        // 竖笔画让错开几行的位置也对上一半的行，逐行都对上的真位置不能被它们挡住
        let p = stroked_page(900);
        let tall = |top: u32| image::imageops::crop_imm(&p, 0, top, W, 300).to_image();
        let mut s = StitchSession::new(W, 300, 20, 0, 0.01).unwrap();
        s.push_bgra(&to_bgra(&tall(0)), None, 0.0, 0.0, false).unwrap();
        let mut noisy = tall(150);
        for (x, y, px) in noisy.enumerate_pixels_mut() {
            if mix(x + y * W, 5) % 3 == 0 {
                px.0[1] ^= 1;
            }
        }
        let outcome = s.push_bgra(&to_bgra(&noisy), None, 0.0, 0.0, false);
        assert_eq!(outcome.map(|o| o.top), Ok(150));
    }

    fn sim(matched: usize, compared: usize, mean: f32) -> Similarity {
        Similarity { matched, compared, mean }
    }

    #[test]
    fn a_nearby_offset_sharing_only_vertical_strokes_is_no_rival() {
        let best = sim(110, 110, 0.1);
        // 错开 4 行：对上一半多一点的行，平均差却大出两个数量级
        assert!(!has_rival(&[(100, best), (104, sim(57, 111, 11.0))], 100, &best, None));
        // 对上的行多，平均差还是大得多（平滑内容里错开十来行）：最好的逐行都对上，不算对手
        assert!(!has_rival(&[(100, best), (112, sim(105, 138, 1.4))], 100, &best, None));
        // 平均差差不多好、又对上大部分的行：另一处也像
        assert!(has_rival(&[(100, best), (104, sim(100, 111, 0.5))], 100, &best, None));
        assert!(has_rival(&[(100, best), (240, sim(90, 110, 0.4))], 100, &best, None));
        // 相差两行以内是同一处
        assert!(!has_rival(&[(100, best), (102, sim(110, 110, 0.1))], 100, &best, None));
    }

    #[test]
    fn the_place_the_row_hashes_pointed_at_stays_a_rival() {
        // 重复内容：隔一个周期的位置逐行对得上，真位置（行哈希指出的）因为悬停只对上一半多，不能被它压过去
        let best = sim(68, 68, 0.0);
        assert!(!has_rival(&[(100, best), (294, sim(50, 87, 1.29))], 100, &best, None));
        assert!(has_rival(&[(100, best), (294, sim(50, 87, 1.29))], 100, &best, Some(294)));
        assert!(has_rival(&[(100, best), (294, sim(50, 87, 1.29))], 100, &best, Some(293)));
    }

    #[test]
    fn a_nearby_offset_matching_far_fewer_rows_is_no_rival() {
        // 最好的位置自己也只对上七成（画面里有随滚动错位的部分、平均差不小）：别处对上的行比例低得多，平均差只大两三倍
        let best = sim(161, 222, 3.7);
        assert!(!has_rival(&[(100, best), (112, sim(85, 222, 9.0))], 100, &best, None));
        // 对上的行比例差不多，平均差也没大多少：不能分出高下
        assert!(has_rival(&[(100, best), (112, sim(150, 222, 9.0))], 100, &best, None));
        // 最好的位置只比了十几行：大片重叠里零星对上的几行（占不到三分之一）不算像
        let few = sim(17, 17, 0.07);
        assert!(!has_rival(&[(100, few), (-300, sim(9, 61, 16.0))], 100, &few, None));
        assert!(has_rival(&[(100, few), (-300, sim(30, 61, 16.0))], 100, &few, None));
    }

    #[test]
    fn a_best_position_with_little_evidence_keeps_its_rivals() {
        // 只比了十几行（整帧几乎没变，只剩原地变了的几行）：错开几行的位置也对上一半，不能凭它定位
        let best = sim(13, 15, 2.4);
        assert!(has_rival(&[(100, best), (104, sim(8, 15, 11.0))], 100, &best, None));
        assert!(has_rival(&[(100, best), (112, sim(11, 15, 30.0))], 100, &best, None));
    }

    #[test]
    fn a_best_position_matching_only_part_of_the_frame_keeps_its_rivals() {
        // 画面里一部分各自滚动（实测数）：最好的位置比了很多行，却只对上一半多一点，别处对上三成多，不能凭它定位
        let best = sim(109, 190, 3.49);
        assert!(has_rival(&[(120, best), (116, sim(64, 192, 8.99)), (117, sim(65, 192, 8.53))], 120, &best, None));
        // 对上的行不到四分之一的零星位置不算
        assert!(!has_rival(&[(120, best), (116, sim(55, 240, 9.0))], 120, &best, None));
    }

    /// 和 `page` 一样的文字段落，宽高自定，`seed` 不同内容就不同。
    fn text_page(width: u32, height: u32, seed: u32) -> RgbaImage {
        RgbaImage::from_fn(width, height, |x, y| {
            let line = y / 6 + seed;
            let ink = line % 7 < 5 && mix(line, 1) % 4 != 0 && y % 6 < 4 && mix(line * 8 + y % 6, x / 3) % 3 == 0;
            if ink { Rgba([20, 40, 60, 255]) } else { Rgba([250, 250, 250, 255]) }
        })
    }

    const PANEL_W: u32 = 400;
    const PANEL_H: u32 = 240;

    /// 选区里 `panel` 这几列是不跟着滚的侧栏（上面有字），其余是滚到 `top` 的正文。
    fn with_panel(text: &RgbaImage, panel: &std::ops::Range<u32>, top: u32) -> RgbaImage {
        let side = text_page(PANEL_W, PANEL_H, 500);
        RgbaImage::from_fn(PANEL_W, PANEL_H, |x, y| if panel.contains(&x) { *side.get_pixel(x, y) } else { *text.get_pixel(x, top + y) })
    }

    #[test]
    fn a_side_panel_that_stays_put_is_left_out_at_every_step() {
        // 选区一侧有一栏带字的侧栏不跟着滚：按整行比，侧栏在「没滚动」的位置总对得上，正文空白的行又多，
        // 滚半屏时会当成没滚动，滚得再多就接不上。只按侧栏之外的列找，每一帧都接在原位，正文一行不缺
        let text = text_page(PANEL_W, 2200, 0);
        for panel in [0..120, 240..PANEL_W] {
            for step in [60, 120, 180] {
                let mut s = StitchSession::new(PANEL_W, PANEL_H, 20, 0, 0.01).unwrap();
                s.push_bgra(&to_bgra(&with_panel(&text, &panel, 0)), None, 0.0, 0.0, false).unwrap();
                for k in 1..=10 {
                    let top = s.push_bgra(&to_bgra(&with_panel(&text, &panel, k * step)), None, 0.0, 0.0, false).map(|o| o.top);
                    assert_eq!(top, Ok((k * step) as usize), "panel {panel:?}, step {step}, frame {k}");
                }
                let out = exported(&s);
                assert_eq!(out.height(), 10 * step + PANEL_H);
                let lost = (0..out.height()).find(|&y| (0..PANEL_W).any(|x| !panel.contains(&x) && out.get_pixel(x, y) != text.get_pixel(x, y)));
                assert_eq!(lost, None, "panel {panel:?}, step {step}");
            }
        }
    }

    #[test]
    fn a_side_panel_does_not_turn_a_change_in_place_into_a_scroll() {
        // 侧栏不动，正文没滚动、只是一大块原地变了（停下后才加载出来的图片）：只看两侧之外的列，仍在原处
        let text = text_page(PANEL_W, 1000, 0);
        let panel = 0..120;
        let mut loaded = with_panel(&text, &panel, 120);
        for (x, y, px) in loaded.enumerate_pixels_mut() {
            if (140..340).contains(&x) && (60..140).contains(&y) {
                *px = Rgba([200, 120, 40, 255]);
            }
        }
        let mut s = StitchSession::new(PANEL_W, PANEL_H, 20, 0, 0.01).unwrap();
        s.push_bgra(&to_bgra(&with_panel(&text, &panel, 0)), None, 0.0, 0.0, false).unwrap();
        assert_eq!(s.push_bgra(&to_bgra(&with_panel(&text, &panel, 120)), None, 0.0, 0.0, false).map(|o| o.top), Ok(120));
        assert_eq!(s.moving_columns(&s.bgra_to_rgba(&to_bgra(&loaded)).unwrap()), Some((140, 340)));
        assert_eq!(s.push_bgra(&to_bgra(&loaded), None, 0.0, 0.0, false).map(|o| o.top), Ok(120));
    }

    #[test]
    fn a_small_change_in_place_is_not_a_side_panel() {
        // 原地变了窄窄一条（闪烁的光标、小动图），两侧都没动，但剩下的列太少，不当作侧栏
        let text = text_page(PANEL_W, 600, 0);
        let mut s = StitchSession::new(PANEL_W, PANEL_H, 20, 0, 0.01).unwrap();
        s.push_bgra(&to_bgra(&image::imageops::crop_imm(&text, 0, 0, PANEL_W, PANEL_H).to_image()), None, 0.0, 0.0, false).unwrap();
        let mut blink = image::imageops::crop_imm(&text, 0, 0, PANEL_W, PANEL_H).to_image();
        for y in 100..118 {
            blink.put_pixel(200, y, Rgba([0, 0, 0, 255]));
        }
        assert_eq!(s.moving_columns(&s.bgra_to_rgba(&to_bgra(&blink)).unwrap()), None);
        assert_eq!(s.push_bgra(&to_bgra(&blink), None, 0.0, 0.0, false).map(|o| o.top), Ok(0));
    }

    #[test]
    fn a_side_panel_does_not_stop_a_jump_back_to_the_start() {
        // 侧栏不动，正文从末尾一下跳回开头（Home）：超出上一帧附近，只看侧栏之外的列找不到；
        // 按整行在全图里找，开头那一帧的侧栏也对得上
        let text = text_page(PANEL_W, 2000, 0);
        let panel = 0..120;
        let mut s = StitchSession::new(PANEL_W, PANEL_H, 20, 0, 0.01).unwrap();
        for k in 0..=8 {
            s.push_bgra(&to_bgra(&with_panel(&text, &panel, k * 120)), None, 0.0, 0.0, false).unwrap();
        }
        assert_eq!(s.push_bgra(&to_bgra(&with_panel(&text, &panel, 0)), None, 0.0, 0.0, false).map(|o| o.top), Ok(0));
    }

    #[test]
    fn a_part_that_does_not_scroll_does_not_hold_the_frame_in_place() {
        // 选区左边一块不跟着滚（侧栏、输入框），右边的内容滚了 30 行：右边空白的那些行连同左边一起和上一帧相同，
        // 行哈希就说没滚动；可大半行都变了，要复核，按跟着滚的内容接
        let p = page(600);
        let side: Vec<[u8; 4]> = (0..H).map(|y| { let v = (mix(y, 77) % 200) as u8; [v, 255 - v, 90, 255] }).collect();
        let shot = |t: u32| {
            let mut f = frame(&p, t);
            for y in 0..H {
                for x in 0..24 {
                    f.put_pixel(x, y, Rgba(side[y as usize]));
                }
            }
            f
        };
        let mut s = session();
        s.push_bgra(&to_bgra(&shot(0)), None, 0.15, 0.0, false).unwrap();
        let outcome = s.push_bgra(&to_bgra(&shot(30)), None, 0.15, 0.0, false).map(|o| o.top);
        assert_eq!(outcome, Ok(30));
    }

    /// 粗笔画的字：每笔高 12 行，整行平均差在错开几行时仍然很小，按行比较分不出真位置和邻位。
    fn bold_page(height: u32) -> RgbaImage {
        RgbaImage::from_fn(W, height, |x, y| {
            let (line, row) = (y / 30, y % 30);
            let stroke = (6..18).contains(&row) && (0..6).any(|k| (mix(line, k) % (W - 30)..mix(line, k) % (W - 30) + 6).contains(&x));
            if stroke { Rgba([40, 40, 40, 255]) } else { Rgba([248, 248, 248, 255]) }
        })
    }

    #[test]
    fn noise_over_bold_strokes_still_joins_by_segments() {
        // 新帧每个像素都抖一点：指纹、平均色都对不上；按行比较时错开几行的位置也大都对得上，分不出来。
        // 按分段比较，真位置几乎每段都对上，邻位在笔画边缘整段对不上
        let p = bold_page(900);
        let tall = |top: u32| image::imageops::crop_imm(&p, 0, top, W, 300).to_image();
        let mut s = StitchSession::new(W, 300, 20, 0, 0.01).unwrap();
        s.push_bgra(&to_bgra(&tall(0)), None, 0.0, 0.0, false).unwrap();
        let mut noisy = tall(150);
        for (x, y, px) in noisy.enumerate_pixels_mut() {
            if mix(x + y * W, 9) % 3 == 0 {
                px.0[1] ^= 1;
            }
        }
        let outcome = s.push_bgra(&to_bgra(&noisy), None, 0.0, 0.0, false);
        assert_eq!(outcome.map(|o| o.top), Ok(150));
    }

    /// 整帧亮一点（换了抗锯齿、伽马）：指纹、平均色都对不上，按行比较也差出了门槛，每段又差得远不到算「变了」。
    fn brighter(img: &RgbaImage, by: u8) -> RgbaImage {
        let mut out = img.clone();
        for px in out.pixels_mut() {
            for c in &mut px.0[..3] {
                *c = c.saturating_add(by);
            }
        }
        out
    }

    #[test]
    fn a_part_that_stays_put_is_left_out_and_a_still_frame_keeps_its_place() {
        // 选区左半边是一块各自滚动的区域（侧栏），这次没动，右半边的正文滚了 30 行，整帧又亮了一点：侧栏在哪个位置
        // 都对不上，按分段比较时不算它，按正文接上。下一帧什么都没动，重叠部分里的侧栏却是第一帧的，哪里都比不出
        // 可信的位置；和刚接上的那帧一样，就是没滚动
        let (text, side) = (page(900), distinct_rows_page(900));
        let shot = |t: u32, by: u8| {
            let f = RgbaImage::from_fn(W, 300, |x, y| if x < 48 { *side.get_pixel(x, y) } else { *text.get_pixel(x, t + y) });
            brighter(&f, by)
        };
        let mut s = StitchSession::new(W, 300, 20, 0, 0.01).unwrap();
        s.push_bgra(&to_bgra(&shot(0, 0)), None, 0.0, 0.0, false).unwrap();
        assert_eq!(s.push_bgra(&to_bgra(&shot(30, 3)), None, 0.0, 0.0, false).map(|o| o.top), Ok(30));
        assert_eq!(s.push_bgra(&to_bgra(&shot(30, 6)), None, 0.0, 0.0, false).map(|o| o.top), Ok(30));
    }

    #[test]
    fn a_repeating_page_scrolled_by_whole_periods_is_not_taken_as_still() {
        // 一列相同的条目（每 30 行重复）一下滚过 10 个周期、又亮了一点：和第一帧看着一样，可滚过几个周期都是这个样子，
        // 不能断定没滚动。它和第一帧并不重叠
        let block = page(30);
        let p = RgbaImage::from_fn(W, 600, |x, y| *block.get_pixel(x, y % 30));
        let mut s = session();
        s.push_bgra(&to_bgra(&frame(&p, 0)), None, 0.0, 0.0, false).unwrap();
        let outcome = s.push_bgra(&to_bgra(&brighter(&frame(&p, 300), 3)), None, 0.0, 0.0, false).map(|o| o.top);
        assert!(matches!(outcome, Err(StitchError::NoOverlap)), "{outcome:?}");
    }

    fn fit_of(mismatched: u32, informative: u32) -> Fit {
        Fit { mismatched, informative, rows: 100 }
    }

    #[test]
    fn a_slowly_worsening_neighbour_is_a_rival_by_segments() {
        // 几乎一样的列表条目、帧根本不重叠（实测数）：最好的位置 23‰ 的段对不上，错开 3 行也只有 125‰，一路缓缓变差，
        // 这块内容错开也像，定不了位置
        let best = fit_of(23, 1000);
        assert!(has_rival_fit(&[(100, best), (103, fit_of(125, 1000))], 100, &best, None));
        // 粗笔画上叠噪声：真位置全对上，错开 3 行就有 129‰ 对不上，是同一处
        let exact = fit_of(0, 1000);
        assert!(!has_rival_fit(&[(100, exact), (103, fit_of(129, 1000))], 100, &exact, None));
        // 相差两行以内是同一处
        assert!(!has_rival_fit(&[(100, best), (102, fit_of(23, 1000))], 100, &best, None));
    }

    #[test]
    fn a_rival_by_segments_must_itself_be_plausible() {
        // 最好的位置两成对不上，倍数放宽到七成；别处对不上一半，本身说不过去，不算
        let best = fit_of(200, 1000);
        assert!(!has_rival_fit(&[(100, best), (140, fit_of(500, 1000))], 100, &best, None));
        assert!(has_rival_fit(&[(100, best), (140, fit_of(400, 1000))], 100, &best, None));
    }

    #[test]
    fn the_place_the_row_hashes_pointed_at_stays_a_rival_by_segments() {
        let best = fit_of(50, 1000);
        assert!(!has_rival_fit(&[(100, best), (160, fit_of(280, 1000))], 100, &best, None));
        assert!(has_rival_fit(&[(100, best), (160, fit_of(280, 1000))], 100, &best, Some(161)));
        // 本身三成多对不上时不算
        assert!(!has_rival_fit(&[(100, best), (160, fit_of(350, 1000))], 100, &best, Some(160)));
    }

    #[test]
    fn a_best_position_by_segments_with_a_lagging_part_holds_only_when_alone() {
        // 实测数：横向截图换了抗锯齿、侧栏落后几行，真位置四成多对不上，别处都对不上七成；稠密页叠噪声同样
        assert!(fit_holds(&fit_of(445, 1000), 0.696, 1000));
        assert!(fit_holds(&fit_of(318, 1000), 0.835, 1000));
        // 停着不动、只有悬停高亮那块变了：那几段在别处碰巧对上三成多，次好的也只差一点，不算
        assert!(!fit_holds(&fit_of(325, 1000), 0.475, 1000));
    }

    #[test]
    fn segments_blank_on_both_sides_do_not_count() {
        // 一行 12 段里只有 2 段有字，放到一片空白上：那两段都对不上。两边都空白的段不参与，
        // 否则十段「对上」会把它摊成只有一成多对不上、看着说得过去
        let (blank, ink) = (6000, 2880);
        let mut line = vec![blank; 12];
        line[3] = ink;
        line[8] = ink;
        let frame = SampledFrame { profiles: vec![line; 40], medians: vec![blank; 40], rows: (0..40).collect(), bins: 12, left: 0, start: 0, end: 40 };
        let fit = frame.fit(&vec![vec![blank; 12]; 40], &[blank; 40], &vec![vec![true; 12]; 40], 0, 40, 0, 1).unwrap();
        assert_eq!((fit.mismatched, fit.informative), (80, 80));
    }

    #[test]
    fn a_handful_of_segments_cannot_place_a_frame() {
        // 有内容的段太少时，几段碰巧对上比例就是零
        assert!(!fit_of(0, 40).usable());
        assert!(fit_of(0, 400).usable());
    }

    #[test]
    fn a_position_found_by_segments_needs_corroboration() {
        // 粗笔画上叠噪声：按行比较最好的位置逐行对上，只是错开几行也像；按分段找到的是同一处
        assert!(fit_confirmed(150, &fit_of(0, 240), 0.129, 151, &sim(30, 30, 0.11)));
        // 几乎一样的列表、停着不动只有悬停变了（实测数）：按行比较一行都没对上，它的「最好」说明不了什么；
        // 按分段找到的那处错开几行也只有两成多对不上，是别名
        assert!(!fit_confirmed(505, &fit_of(17, 326), 0.264, 505, &sim(0, 36, 6.2)));
        // 另一段（实测数）：按行比较说得过去，但不是同一处；别处只差到四成多
        assert!(!fit_confirmed(433, &fit_of(4, 99), 0.425, 411, &sim(34, 55, 3.1)));
        // 按行比较无从下手（整帧亮了一点），按分段找到的位置之外都对不上七成：可信
        assert!(fit_confirmed(30, &fit_of(0, 196), 0.702, 72, &sim(3, 114, 38.8)));
    }

    #[test]
    fn a_best_position_by_segments_must_cover_enough_of_what_changed() {
        // 几乎一样的列表、帧里变了的有内容的段 696 段（实测数）：只重叠一截、比到 87 段的别名位置对得最好，
        // 真位置因为悬停反而对不上，不能凭这一小截定位
        assert!(!fit_holds(&fit_of(6, 87), 1.0, 696));
        // 各自滚动的侧栏占了大半帧，比到的仍有变了的一半
        assert!(fit_holds(&fit_of(6, 348), 1.0, 696));
    }

    #[test]
    fn a_frame_overlapping_too_little_is_not_moved_to_the_nearest_spot() {
        // 换了抗锯齿后一下滚了大半屏，与结果只重叠 19 行，少于按像素找时要求的重叠，真正的位置不在比较之列；
        // 每 8 行相同（竖笔画），错开 3 行还有一大半对得上。贴着比较范围边上的这个位置不能当成找到了
        let banded = |smooth| {
            let ink = even_ink_page(80, smooth);
            RgbaImage::from_fn(W, 600, move |x, y| *ink.get_pixel(x, y / 8))
        };
        let (sharp, smooth) = (banded(false), banded(true));
        let mut s = session();
        for t in [0u32, 30, 60] {
            s.push_bgra(&to_bgra(&frame(&sharp, t)), None, 0.0, 0.0, false).unwrap();
        }
        let outcome = s.push_bgra(&to_bgra(&frame(&smooth, 131)), None, 0.0, 0.0, false).map(|o| o.top);
        assert!(matches!(outcome, Ok(131) | Err(StitchError::NoOverlap)), "{outcome:?}");
    }

    #[test]
    fn a_lagging_part_does_not_pull_the_frame_off() {
        // 换了抗锯齿后整帧只剩一段还没重绘、又落后了 3 行（页面自己挪位的侧栏），行哈希只能靠它对上，位置差 3 行；
        // 整帧一比对不上，按像素找回真正的位置。往回滚到结果里面和往前伸出末尾都一样
        let (sharp, smooth) = (even_ink_page(450, false), even_ink_page(450, true));
        let lagging = |t: u32| {
            let mut f = frame(&smooth, t);
            for y in 30..50 {
                for x in 0..W {
                    f.put_pixel(x, y, *sharp.get_pixel(x, t + y - 3));
                }
            }
            f
        };
        let mut s = session();
        for t in [0u32, 30, 60, 90, 120] {
            s.push_bgra(&to_bgra(&frame(&sharp, t)), None, 0.0, 0.0, false).unwrap();
        }
        for t in [60u32, 140] {
            assert_eq!(s.push_bgra(&to_bgra(&lagging(t)), None, 0.0, 0.0, false).map(|o| o.top), Ok(t as usize), "frame at {t}");
        }
    }

    #[test]
    fn a_still_frame_with_a_local_change_keeps_its_place() {
        // 停着不动、只有一大块原地变了（悬停高亮）：与上一帧相同的行是没动的内容，不能只拿变了的那块去找位置
        let p = page(600);
        let mut s = session();
        for t in [0u32, 30, 60] {
            s.push_bgra(&to_bgra(&frame(&p, t)), None, 0.15, 0.0, false).unwrap();
        }
        let mut hovered = frame(&p, 60);
        for y in 30..70 {
            for x in 0..W {
                let px = hovered.get_pixel_mut(x, y);
                px.0[0] = px.0[0].saturating_sub(40);
                px.0[1] = px.0[1].saturating_sub(20);
            }
        }
        assert_eq!(s.push_bgra(&to_bgra(&hovered), None, 0.15, 0.0, false).map(|o| o.top), Ok(60));
    }

    #[test]
    fn a_fixed_header_over_sparse_content_moves_with_the_content() {
        // 大片空白里零星几块内容，顶上一条每行图案都不同的固定标题栏：与上一帧相同的行超过一半，固定栏认不出来。
        // 按像素比较时标题栏的行比内容还多，它总在「没滚动」的位置最像，不能因此把滚动过的帧、或停着不动的帧拉回开头
        let content = distinct_rows_page(900);
        let p = RgbaImage::from_fn(W, 900, |x, y| if y % 70 < 8 { *content.get_pixel(x, y) } else { Rgba([250, 250, 250, 255]) });
        let title = |f: &mut RgbaImage| {
            for y in 0..20 {
                for x in 0..W {
                    let on = (x / 7 + y / 5) % 5 == 0 || y == 19;
                    f.put_pixel(x, y, if on { Rgba([60, 90, 200, 255]) } else { Rgba([245, 247, 252, 255]) });
                }
            }
        };
        push_and_track_with(&p, &[200, 220, 240, 240, 260, 280, 280, 300, 320, 320], title);
    }

    #[test]
    fn rollback_keeps_the_result_and_tracks_the_position() {
        let p = distinct_rows_page(900);
        push_and_track(&p, &[0, 60, 120, 180, 240, 300, 240, 180, 120, 180, 240, 300, 360, 420, 480, 540, 600]);
    }

    #[test]
    fn finds_a_frame_far_from_the_previous_one() {
        // 从末尾一下跳回开头，超出上一帧附近的搜索窗口，靠全图搜索定位
        let p = distinct_rows_page(900);
        push_and_track(&p, &[0, 60, 120, 180, 240, 300, 360, 420, 480, 0, 60, 540, 600]);
    }

    #[test]
    fn a_far_jump_back_does_not_stick_to_the_other_end() {
        // 一下跳回开头附近，上一帧附近找不到；结果末尾的空白和新帧开头的空白也对得上，但那在滚动方向的反面，
        // 不能凑合接上，要再全图找到真正的位置
        let p = page(1600);
        for last in [440, 480, 540] {
            let mut tops = vec![600, 640, 680, 640, 600, 560, 520, 560, 600, 640, 680, 720];
            tops.push(last);
            push_and_track(&p, &tops);
        }
    }

    #[test]
    fn jump_back_over_blank_rows_finds_the_real_position() {
        // 文字页段落之间是空白行，附近窗口里处处能"对上"空白，不能当作位置
        let p = page(1300);
        let mut tops: Vec<u32> = (0..=10).map(|k| k * 60).collect();
        tops.extend([0, 60, 660, 720]);
        push_and_track(&p, &tops);
    }

    #[test]
    fn upward_capture_keeps_every_row_however_long() {
        // 重叠 60 行；长图远超一屏后，往上长的那一头仍然接得上
        let p = distinct_rows_page(2400);
        let tops: Vec<u32> = (0..=77).rev().map(|k| k * 30).collect();
        push_and_track(&p, &tops);
    }

    #[test]
    fn scrolling_past_the_start_grows_the_other_end() {
        // 从中间开始：先往下再往上越过起点，或先往上再往下越过起点
        let p = page(1600);
        push_and_track(&p, &[600, 660, 720, 660, 600, 540, 480, 420, 360]);
        push_and_track(&p, &[600, 540, 480, 540, 600, 660, 720, 780, 840]);
    }

    #[test]
    fn fixed_bars_stay_at_the_outer_edges_both_ways() {
        // 往下长时新帧的标题栏不接进来，往上长时结果顶上的旧标题栏换成新帧的；底栏同理
        let p = distinct_rows_page(1200);
        let tops = [600, 630, 660, 630, 600, 570, 540, 510, 540, 600, 690];
        push_and_track_with(&p, &tops, header);
        push_and_track_with(&p, &tops, footer);
    }

    #[test]
    fn unknown_heading_follows_the_last_movement() {
        // 条目重复：伸出开头和落在结果之内都对得上，后者还更长。只有第二帧带方向（之后是键盘翻页、手动截图），
        // 靠最近一次位置变化的方向接着往上长
        let p = repeating_page(900, 100);
        let tops: Vec<u32> = (0..=10).rev().map(|k| 300 + k * 30).collect();
        let mut s = session();
        for (k, &t) in tops.iter().enumerate() {
            let heading = if k == 1 { Some(Heading::Up) } else { None };
            let top_ratio = if heading == Some(Heading::Up) { 0.05 } else { 0.15 };
            let outcome = s.push_bgra(&to_bgra(&frame(&p, t)), heading, top_ratio, 0.0, false).unwrap();
            assert_eq!(outcome.top, 0, "frame at {t}");
        }
        assert_eq!(s.last_move(), Some(Heading::Up));
        assert_eq!(exported(&s), region(&p, 300, 600 + H));
    }

    #[test]
    fn local_differences_inside_the_overlap_stay_out_of_the_result() {
        // 光标停在截图区中间时，每帧中间那一行都带着悬停高亮（第一帧截下时光标还不在那里）
        fn hovered(p: &RgbaImage, top: u32) -> RgbaImage {
            let mut f = frame(p, top);
            for y in 40..46 {
                for x in 0..W {
                    f.put_pixel(x, y, Rgba([200, 225, 250, 255]));
                }
            }
            f
        }
        let p = distinct_rows_page(900);
        for tops in [(0..=30).map(|k| k * 20).collect::<Vec<u32>>(), (0..=30).rev().map(|k| k * 20).collect()] {
            let mut s = session();
            s.push_bgra(&to_bgra(&frame(&p, tops[0])), None, 0.15, 0.0, false).unwrap();
            for pair in tops.windows(2) {
                let heading = if pair[1] > pair[0] { Heading::Down } else { Heading::Up };
                let top_ratio = if heading == Heading::Up { 0.05 } else { 0.15 };
                s.push_bgra(&to_bgra(&hovered(&p, pair[1])), Some(heading), top_ratio, 0.0, false).unwrap();
            }
            assert_eq!(exported(&s), region(&p, 0, 600 + H));
        }
    }

    #[test]
    fn hover_next_to_a_fixed_bar_stays_out_of_the_result() {
        // 往上长时结果顶上是旧标题栏、往下长时末尾是旧底栏，那一头对不上；悬停高亮又把匹配段截成两截，
        // 较长的一截在高亮另一侧。接缝要落在旧固定栏旁边，不能把高亮带进来
        fn shot(p: &RgbaImage, top: u32, bar: fn(&mut RgbaImage), hover: std::ops::Range<u32>) -> RgbaImage {
            let mut f = frame(p, top);
            bar(&mut f);
            for y in hover {
                for x in 0..W {
                    f.put_pixel(x, y, Rgba([200, 225, 250, 255]));
                }
            }
            f
        }
        let p = distinct_rows_page(900);
        let cases: [(Vec<u32>, fn(&mut RgbaImage), std::ops::Range<u32>); 2] = [
            ((0..=15).map(|k| 600 - k * 20).collect(), header, 50..56),
            ((0..=15).map(|k| 300 + k * 20).collect(), footer, 34..40),
        ];
        for (tops, bar, hover) in cases {
            let mut s = session();
            s.push_bgra(&to_bgra(&shot(&p, tops[0], bar, 0..0)), None, 0.15, 0.0, false).unwrap();
            for pair in tops.windows(2) {
                let heading = heading_between(Some(pair[0]), pair[1]);
                let outcome = s.push_bgra(&to_bgra(&shot(&p, pair[1], bar, hover.clone())), heading, top_ratio(heading), 0.0, false);
                assert!(outcome.is_ok(), "frame at {}", pair[1]);
            }
            let (lo, hi) = (*tops.iter().min().unwrap(), *tops.iter().max().unwrap());
            let mut expected = region(&p, lo, hi + H);
            bar(&mut expected);
            assert_eq!(exported(&s), expected);
        }
    }

    /// `blank` 那几行还没加载出来，是白的。
    fn loading(p: &RgbaImage, top: u32, blank: std::ops::Range<u32>, bar: fn(&mut RgbaImage)) -> RgbaImage {
        let mut f = frame(p, top);
        for y in blank {
            for x in 0..W {
                f.put_pixel(x, y, Rgba([255, 255, 255, 255]));
            }
        }
        bar(&mut f);
        f
    }

    #[test]
    fn content_loading_in_place_at_either_end_replaces_the_blank() {
        // 停在一头时新露出的部分还白着，加载完在同一位置又截一次，长图那一头换成加载好的。
        // 白的超过半屏时，没变的那半截和内容滚过固定栏一模一样，不能因此接不上
        let p = distinct_rows_page(900);
        let no_bar: fn(&mut RgbaImage) = |_| {};
        let cases: [(&[u32], u32, std::ops::Range<u32>); 4] = [
            (&[0, 30, 60, 90], 150, 30..H),
            (&[0, 30, 60, 90], 110, 70..H),
            (&[600, 570, 540, 510], 450, 0..60),
            (&[600, 570, 540, 510], 490, 0..20),
        ];
        for (tops, stop, blank) in cases {
            for bar in [no_bar, header, footer] {
                let mut s = push_and_track_with(&p, tops, bar);
                let blank_frame = loading(&p, stop, blank.clone(), bar);
                assert!(s.push_bgra(&to_bgra(&blank_frame), None, 0.15, 0.0, false).is_ok(), "blank at {stop}");
                let mut loaded = frame(&p, stop);
                bar(&mut loaded);
                let outcome = s.push_bgra(&to_bgra(&loaded), None, 0.15, 0.0, false);
                let top = if stop > tops[0] { (stop - tops[0]) as usize } else { 0 };
                assert_eq!(outcome.map(|o| o.top), Ok(top), "loaded at {stop}, blank {blank:?}");
                let (lo, hi) = (stop.min(tops[0]), stop.max(tops[0]));
                let mut expected = region(&p, lo, hi + H);
                bar(&mut expected);
                assert_eq!(exported(&s), expected, "loaded at {stop}, blank {blank:?}");
            }
        }
    }

    /// 每行都不一样、高过匹配时忽略的结果顶部（帧高的 15%）的标题栏：参与定位时会把帧钉在结果开头。
    fn titled(img: &mut RgbaImage) {
        for y in 0..20 {
            for x in 0..W {
                let v = (mix(y, x / 8 + 101) & 0xFF) as u8;
                img.put_pixel(x, y, Rgba([v, 255 - v, 90, 255]));
            }
        }
    }

    #[test]
    fn a_far_jump_under_a_title_bar_is_still_reported() {
        // 除了标题栏整屏都变了，看着也像原地加载；但这是滚过了一整屏，不能靠标题栏把它接在开头
        let p = distinct_rows_page(900);
        for before in [&[0u32][..], &[0, 40, 80]] {
            let mut s = push_and_track_with(&p, before, titled);
            let snapshot = exported(&s);
            let mut far = frame(&p, 500);
            titled(&mut far);
            assert_eq!(s.push_bgra(&to_bgra(&far), None, 0.15, 0.0, false), Err(StitchError::NoOverlap), "after {before:?}");
            assert_eq!(exported(&s), snapshot);
        }
    }

    #[test]
    fn crop_cuts_at_the_latest_frame_and_growth_goes_on() {
        let p = distinct_rows_page(900);
        let mut s = push_and_track(&p, &[0, 60, 120, 180, 240, 300, 240, 180]);
        assert_eq!(s.crop_bottom(), 300 - 180);
        assert_eq!(exported(&s), region(&p, 0, 180 + H));
        assert_eq!(s.crop_top(), 180);
        assert_eq!(exported(&s), region(&p, 180, 180 + H));
        assert_eq!((s.crop_top(), s.crop_bottom()), (0, 0));
        // 裁完照常往两头长
        for (t, heading) in [(120, Heading::Up), (60, Heading::Up), (120, Heading::Down), (240, Heading::Down), (300, Heading::Down)] {
            let top_ratio = if heading == Heading::Up { 0.05 } else { 0.15 };
            s.push_bgra(&to_bgra(&frame(&p, t)), Some(heading), top_ratio, 0.0, false).unwrap();
        }
        assert_eq!(exported(&s), region(&p, 60, 300 + H));
    }

    #[test]
    fn first_frame_is_kept_as_is() {
        let p = page(300);
        let f = frame(&p, 0);
        let mut s = session();
        let outcome = s.push_bgra(&to_bgra(&f), None, 0.15, 0.0, false).unwrap();
        assert_eq!(outcome, PushOutcome { head_cut: 0, head_rows: 0, keep: 0, skip: 0, top: 0 });
        assert_eq!(exported(&s), f);
    }

    #[test]
    fn growing_the_top_reports_what_changed() {
        let p = distinct_rows_page(900);
        let mut s = session();
        s.push_bgra(&to_bgra(&frame(&p, 300)), None, 0.15, 0.0, false).unwrap();
        let outcome = s.push_bgra(&to_bgra(&frame(&p, 250)), Some(Heading::Up), 0.05, 0.0, false).unwrap();
        assert_eq!(outcome.top, 0);
        assert_eq!(outcome.head_rows - outcome.head_cut, 50);
        assert_eq!(exported(&s), region(&p, 250, 300 + H));
    }

    #[test]
    fn no_overlap_leaves_session_unchanged() {
        let p = page(900);
        let mut s = session();
        s.push_bgra(&to_bgra(&frame(&p, 0)), None, 0.15, 0.0, false).unwrap();
        let before = exported(&s);
        let noise = RgbaImage::from_fn(W, H, |x, y| {
            let v = (mix(x, y) & 0xFF) as u8;
            Rgba([v, v ^ 0x5A, v ^ 0xA5, 255])
        });
        assert_eq!(s.push_bgra(&to_bgra(&noise), None, 0.15, 0.0, false), Err(StitchError::NoOverlap));
        assert_eq!(exported(&s), before);
    }

    #[test]
    fn rejects_frames_of_the_wrong_size() {
        let mut s = session();
        let err = s.push_bgra(&[0u8; 16], None, 0.0, 0.0, false).unwrap_err();
        assert!(matches!(err, StitchError::InvalidFrame(_)));
        assert_eq!(s.height(), 0);
    }

    #[test]
    fn alpha_is_forced_opaque() {
        let p = page(300);
        let mut bgra = to_bgra(&frame(&p, 0));
        bgra.chunks_exact_mut(4).for_each(|px| px[3] = 0);
        let mut s = session();
        s.push_bgra(&bgra, None, 0.0, 0.0, false).unwrap();
        assert!(s.export_bgra().chunks_exact(4).all(|px| px[3] == 255));
    }

    #[test]
    fn clear_releases_the_result() {
        let p = page(300);
        let mut s = session();
        s.push_bgra(&to_bgra(&frame(&p, 0)), None, 0.0, 0.0, false).unwrap();
        s.clear();
        assert_eq!(s.height(), 0);
        assert!(s.export_bgra().is_empty());
    }

    #[test]
    fn bottom_ignore_follows_the_frame_height() {
        assert_eq!(search_range((0, 640), 640, 640, 0.0, 0.05), (0, 608));
        assert_eq!(search_range((20_000 - 1280, 20_000), 20_000, 640, 0.0, 0.05), (20_000 - 1280, 20_000 - 32));
    }

    #[test]
    fn top_ignore_follows_the_frame_height() {
        assert_eq!(search_range((0, 640), 640, 640, 0.15, 0.0), (96, 640));
        assert_eq!(search_range((20_000 - 1280, 20_000), 20_000, 640, 0.15, 0.0), (20_000 - 1280, 20_000));
        // 回滚到长图开头时的窗口：顶部只避开一帧高的 15%
        assert_eq!(search_range((0, 1920), 30_000, 640, 0.15, 0.0), (96, 1920));
    }
}
