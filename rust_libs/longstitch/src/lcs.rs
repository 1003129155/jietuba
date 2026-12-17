//! 两个行哈希序列的公共连续段，用来列出重叠候选。

use std::collections::{HashMap, HashSet};

/// 前 `top_k` 个最长、在 seq1 里互不重叠的公共连续段，每项为 (seq1 起点, seq2 起点, 长度)。
///
/// 只从连续匹配段的开头扩展：段中间的起点只是更长段的后缀，空白行的哈希大量重复时逐对扩展的代价会成倍放大。
/// 少了这些后缀，个别情况下入选的候选会与逐对扩展不同。
pub(crate) fn find_top_common_runs(
    seq1: &[u64],
    seq2: &[u64],
    min_ratio: f32,
    top_k: usize,
) -> Vec<(i32, i32, usize)> {
    top_common_substrings(seq1, seq2, min_ratio, top_k, true)
}

/// `maximal_only` 为 false 时逐对扩展，只在测试里用来对照。
fn top_common_substrings(
    seq1: &[u64],
    seq2: &[u64],
    min_ratio: f32,
    top_k: usize,
    maximal_only: bool,
) -> Vec<(i32, i32, usize)> {
    let m = seq1.len();
    let n = seq2.len();
    let min_length = ((m.min(n) as f32 * min_ratio) as usize).max(1);

    // 找到所有公共哈希值
    let set1: HashSet<u64> = seq1.iter().copied().collect();
    let set2: HashSet<u64> = seq2.iter().copied().collect();
    let common_hashes: HashSet<u64> = set1.intersection(&set2).copied().collect();

    if common_hashes.is_empty() {
        return Vec::new();
    }

    // 为每个公共哈希值找到所有出现位置
    let mut hash_positions: HashMap<u64, (Vec<usize>, Vec<usize>)> = HashMap::new();
    for &hash in &common_hashes {
        let pos_i: Vec<usize> = seq1
            .iter()
            .enumerate()
            .filter(|(_, &h)| h == hash)
            .map(|(i, _)| i)
            .collect();
        let pos_j: Vec<usize> = seq2
            .iter()
            .enumerate()
            .filter(|(_, &h)| h == hash)
            .map(|(i, _)| i)
            .collect();
        hash_positions.insert(hash, (pos_i, pos_j));
    }

    // 扩展每个匹配点为最大子串
    let mut substrings = Vec::new();
    for (pos_i_list, pos_j_list) in hash_positions.values() {
        for &start_i in pos_i_list {
            for &start_j in pos_j_list {
                if maximal_only && start_i > 0 && start_j > 0 && seq1[start_i - 1] == seq2[start_j - 1] {
                    continue;
                }
                let mut length = 0;
                while start_i + length < m
                    && start_j + length < n
                    && seq1[start_i + length] == seq2[start_j + length]
                {
                    length += 1;
                }

                if length >= min_length {
                    substrings.push((start_i as i32, start_j as i32, length));
                }
            }
        }
    }

    if substrings.is_empty() {
        return Vec::new();
    }

    // 候选来自 HashMap 遍历，顺序每次运行都不同；长度相同时按位置定序，
    // 同样的输入才总得到同样的结果。优先靠近 seq1 末尾的位置，正常滚动时重叠就在那里。
    substrings.sort_by(|a, b| b.2.cmp(&a.2).then(b.0.cmp(&a.0)).then(a.1.cmp(&b.1)));
    substrings.dedup();

    // 选择不重叠的前 top_k 个
    let mut selected = Vec::new();
    let mut used_ranges: Vec<(usize, usize)> = Vec::new();

    for (start_i, start_j, length) in substrings {
        let end_i = start_i as usize + length;

        let has_significant_overlap = used_ranges.iter().any(|(used_start, used_end)| {
            let overlap_start = (*used_start).max(start_i as usize);
            let overlap_end = (*used_end).min(end_i);

            if overlap_end > overlap_start {
                let overlap_length = overlap_end - overlap_start;
                overlap_length > length / 2
            } else {
                false
            }
        });

        if !has_significant_overlap {
            selected.push((start_i, start_j, length));
            used_ranges.push((start_i as usize, end_i));

            if selected.len() >= top_k {
                break;
            }
        }
    }

    selected
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sequence(seed: u64, len: usize, symbols: u64) -> Vec<u64> {
        let mut state = seed;
        (0..len)
            .map(|_| {
                state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
                (state >> 33) % symbols
            })
            .collect()
    }

    #[test]
    fn runs_only_keeps_the_best_candidate() {
        // 符号很少时重复极多，逐对扩展与只从段开头扩展的首选候选必须一致
        for seed in 0..200 {
            let seq1 = sequence(seed, 400, 3);
            let seq2 = sequence(seed + 1000, 120, 3);
            let exhaustive = top_common_substrings(&seq1, &seq2, 0.01, 5, false);
            let runs = find_top_common_runs(&seq1, &seq2, 0.01, 5);
            assert_eq!(exhaustive.first(), runs.first(), "seed {seed}");
        }
    }
}
