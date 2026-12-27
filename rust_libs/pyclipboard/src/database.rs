use parking_lot::Mutex;
use rusqlite::{Connection, OptionalExtension, params, params_from_iter};
use rusqlite::functions::FunctionFlags;
use rusqlite::types::{Value, ValueRef};
use crate::file_kind;
use crate::group_kind::{self, FilterRule};
use crate::text_kind;
use crate::types::{PyClipboardItem, PyGroup};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

// 压缩阈值：超过 100KB 的 data 用 zstd 压缩
const COMPRESS_THRESHOLD: usize = 100 * 1024;

/// 读一条记录要的列，顺序与 item_from_row 对应
const ITEM_COLUMNS: &str = "id, title, content, html_content, content_type, image_id, thumbnail, is_pinned, \
                            paste_count, source_app, char_count, created_at, updated_at, COALESCE(sub_kind, ''), group_id";

/// 历史的显示顺序，要和按类型取页的两个索引的排序列一致
const HISTORY_ORDER: &str = "ORDER BY is_pinned DESC, item_order DESC";

/// 分组内的显示顺序。组内顺序单独一列，历史里的移到最前、重复复制不会挪动分组里的位置
const GROUP_ORDER: &str = "ORDER BY is_pinned DESC, group_order ASC";

/// 未分组的内容没有组内顺序，按复制先后
const UNGROUPED_ORDER: &str = "ORDER BY is_pinned DESC, item_order ASC";

/// 文本和文件子类型判定规则的版本，存在 PRAGMA user_version；text_kind 或 file_kind 的规则改了就加一，
/// 打开库时重判全部文本和文件
const SUB_KIND_RULES_VERSION: i64 = 2;

/// 按内容判出的子类型；图片没有子类型
fn detect_sub_kind(content_type: &str, content: &str, color_marked: bool) -> &'static str {
    match content_type {
        "text" => text_kind::detect(content, color_marked),
        "file" => file_kind::detect(&file_kind::paths(content)),
        _ => text_kind::PLAIN,
    }
}

/// 要写进库的子类型：调用方给了（带取色标记）就用，没给就按内容判
fn sub_kind_of(item: &PyClipboardItem) -> String {
    if item.sub_kind.is_empty() {
        detect_sub_kind(&item.content_type, &item.content, false).to_string()
    } else {
        item.sub_kind.clone()
    }
}

/// 排到最上面用的 item_order：比现有最大值大 1000
const TOP_ORDER: &str = "(SELECT COALESCE(MAX(item_order), 0) + 1000 FROM clipboard)";

/// 既没置顶、也没加入分组的条目：一键清理和超出条数上限时只删这些
const UNPROTECTED: &str = "is_pinned = 0 AND group_id IS NULL";

fn now() -> i64 {
    chrono::Local::now().timestamp()
}

/// 把几条记录整块排到历史最前，彼此的先后不变，不存在的跳过。
/// 离开分组的记录也走这里：留在原来的位置就是最旧的，会先被条数上限清掉
fn raise_to_top(conn: &Connection, ids: &[i64]) -> rusqlite::Result<()> {
    let mut ordered: Vec<(i64, i64)> = Vec::with_capacity(ids.len());
    for id in ids {
        let order = conn.query_row("SELECT item_order FROM clipboard WHERE id = ?", params![id], |row| row.get(0)).optional()?;
        if let Some(order) = order {
            ordered.push((order, *id));
        }
    }
    // 原来靠下的先挪，最后挪的排在最上面
    ordered.sort();
    let top: i64 = conn.query_row("SELECT COALESCE(MAX(item_order), 0) FROM clipboard", [], |row| row.get(0))?;
    for (index, (_, id)) in ordered.iter().enumerate() {
        conn.execute("UPDATE clipboard SET item_order = ? WHERE id = ?", params![top + 1000 * (index as i64 + 1), id])?;
    }
    Ok(())
}

/// 把几条记录按传入的先后整块放进分组，见 move_items_to_group；不接受其中任何一条时报错，由调用方放弃事务
fn join_group(tx: &Connection, ids: &[i64], group_id: i64, at_top: bool) -> Result<(), String> {
    let failed = |e: rusqlite::Error| format!("移动到分组失败: {}", e);
    let now = now();
    let group_type: Option<i64> = tx
        .query_row("SELECT group_type FROM groups WHERE id = ?", params![group_id], |row| row.get(0))
        .optional()
        .map_err(failed)?;
    let Some(group_type) = group_type else {
        return Err("分组不存在".to_string());
    };
    let mut joining: Vec<i64> = Vec::with_capacity(ids.len());
    for id in ids {
        let item: Option<(String, String, bool)> = tx
            .query_row(
                "SELECT content_type, COALESCE(sub_kind, ''), group_id IS ?2 FROM clipboard WHERE id = ?1",
                params![id, group_id],
                |row| Ok((row.get(0)?, row.get(1)?, row.get(2)?)),
            )
            .optional()
            .map_err(failed)?;
        let Some((content_type, sub_kind, in_group)) = item else { continue };
        if !group_kind::accepts(group_type, &content_type, &sub_kind) {
            return Err("该分组不接受这类内容".to_string());
        }
        if !in_group && !joining.contains(id) {
            joining.push(*id);
        }
    }
    // 边缘序号是块里离现有内容最近的一条：最前时块从它往上排，最后时从它往下排
    let edge: i64 = tx
        .query_row(&format!("SELECT {} FROM clipboard WHERE group_id = ?", OrderScope::GroupItems(group_id).edge_expr(at_top)), params![group_id], |row| row.get(0))
        .map_err(failed)?;
    for (index, id) in joining.iter().enumerate() {
        let offset = if at_top { index as i64 + 1 - joining.len() as i64 } else { index as i64 };
        tx.execute(
            "UPDATE clipboard SET group_id = ?, group_order = ?, updated_at = ? WHERE id = ?",
            params![group_id, edge + 1000 * offset, now, id],
        ).map_err(failed)?;
    }
    Ok(())
}

fn item_from_row(row: &rusqlite::Row) -> rusqlite::Result<PyClipboardItem> {
    Ok(PyClipboardItem {
        id: row.get(0)?,
        title: row.get(1)?,
        content: row.get(2)?,
        html_content: row.get(3)?,
        content_type: row.get(4)?,
        image_id: row.get(5)?,
        thumbnail: row.get(6)?,
        is_pinned: row.get::<_, i64>(7)? != 0,
        paste_count: row.get(8)?,
        source_app: row.get(9)?,
        char_count: row.get(10)?,
        created_at: row.get(11)?,
        updated_at: row.get(12)?,
        sub_kind: row.get(13)?,
        group_id: row.get(14)?,
    })
}

/// 类型、来源和时间范围的条件，历史和分组内共用
fn push_filter_conditions(filter: &FilterRule, start_time: Option<i64>, end_time: Option<i64>,
                          where_clauses: &mut Vec<String>, params_vec: &mut Vec<Value>) {
    let (conditions, filter_params) = filter.sql_conditions();
    where_clauses.extend(conditions.into_iter().map(|condition| format!("({condition})")));
    params_vec.extend(filter_params);

    if let Some(start) = start_time {
        where_clauses.push("created_at >= ?".to_string());
        params_vec.push(Value::from(start));
    }

    if let Some(end) = end_time {
        where_clauses.push("created_at < ?".to_string());
        params_vec.push(Value::from(end));
    }
}

/// 搜索比较用的小写：逐字转，词尾的 ς 也当 σ。str::to_lowercase 会按词尾把 Σ 转成 ς，
/// 逐字转只会得到 σ，搜索词和正文必须用同一种转法
fn fold_case(c: char) -> impl Iterator<Item = char> {
    c.to_lowercase().map(|c| if c == 'ς' { 'σ' } else { c })
}

/// contains_folded 的第二个参数
fn fold_needle(search: &str) -> String {
    search.chars().flat_map(fold_case).collect()
}

fn single_uppercase(c: char) -> Option<char> {
    let mut upper = c.to_uppercase();
    match (upper.next(), upper.next()) {
        (Some(c), None) => Some(c),
        _ => None,
    }
}

/// (转小写后的首字, 原字)，原字既不是首字本身也不是它的单字大写，如 İ→i、K（开尔文）→k、ǅ→ǆ。
/// 按首字排序，每个首字至多一个；从全部码位里找，第一次搜带大小写的非英文词时建一次
fn odd_capitals() -> &'static [(char, char)] {
    static TABLE: OnceLock<Vec<(char, char)>> = OnceLock::new();
    TABLE.get_or_init(|| {
        let mut table: Vec<(char, char)> = (0..=char::MAX as u32)
            .filter_map(char::from_u32)
            .filter_map(|c| {
                let first = fold_case(c).next()?;
                (first != c && single_uppercase(first) != Some(c)).then_some((first, c))
            })
            .collect();
        table.sort_unstable();
        table
    })
}

/// 不区分大小写的包含判断，needle 已由 fold_needle 转好。每行都要过一遍，所以尽量不转小写：
/// 英文搜索词逐字节比较（UTF-8 里多字节字符的每个字节都不是 ASCII），没有大小写的词（中日韩文字、数字、标点）
/// 直接找子串，其余只在转小写后以首字开头的字出现的位置转小写比较
fn contains_folded(text: &[u8], needle: &str) -> bool {
    if needle.is_ascii() {
        return contains_ignore_ascii_case(text, needle.as_bytes());
    }
    let Ok(text) = std::str::from_utf8(text) else { return false };
    if needle.chars().all(|c| !c.is_lowercase() && !c.is_uppercase()) {
        return text.contains(needle);
    }
    let first = needle.chars().next().unwrap_or_default();
    let first_upper = single_uppercase(first).unwrap_or(first);
    let table = odd_capitals();
    let odd = table.binary_search_by_key(&first, |&(f, _)| f).map_or(first, |i| table[i].1);
    let length = needle.chars().count();
    let mut at = 0;
    while let Some(offset) = text[at..].find([first, first_upper, odd]) {
        let start = at + offset;
        if text[start..].chars().flat_map(fold_case).take(length).eq(needle.chars()) {
            return true;
        }
        at = start + text[start..].chars().next().map_or(1, char::len_utf8);
    }
    false
}

fn contains_ignore_ascii_case(text: &[u8], needle: &[u8]) -> bool {
    let Some((&first, rest)) = needle.split_first() else { return true };
    if text.len() < needle.len() {
        return false;
    }
    let (lower, upper) = (first.to_ascii_lowercase(), first.to_ascii_uppercase());
    let last = text.len() - needle.len();
    let mut at = 0;
    while let Some(offset) = text[at..=last].iter().position(|&b| b == lower || b == upper) {
        let start = at + offset;
        if text[start + 1..start + needle.len()].eq_ignore_ascii_case(rest) {
            return true;
        }
        at = start + 1;
    }
    false
}

/// 图片按 image_id 存成 images 目录下的 PNG
pub fn image_file(images_dir: &Path, image_id: &str) -> PathBuf {
    images_dir.join(format!("{image_id}.png"))
}

/// 存一张图片。image_id 取自 PNG 内容，所以大小一致的文件就是同一张，不一致的是没写完的，要重写。
/// 先写临时文件再换名，写到一半失败（如磁盘满）时不留下残缺的图片。返回之前是不是还没有这个文件
pub fn store_image_file(images_dir: &Path, image_id: &str, png: &[u8]) -> std::io::Result<bool> {
    let path = image_file(images_dir, image_id);
    let stored = std::fs::metadata(&path).ok();
    if stored.as_ref().is_some_and(|stored| stored.is_file() && stored.len() == png.len() as u64) {
        return Ok(false);
    }
    let temporary = images_dir.join(format!("{image_id}.png.tmp"));
    let result = std::fs::write(&temporary, png).and_then(|_| std::fs::rename(&temporary, &path));
    if result.is_err() {
        let _ = std::fs::remove_file(&temporary);
    }
    result.map(|_| stored.is_none())
}

/// 复制的内容没能存进历史
#[derive(Debug)]
pub struct CaptureFailure {
    pub disk_full: bool,
    pub message: String,
}

/// 连同图片文件一起保存一次复制，png 是 item.image_id 的图片；写图片文件时不占数据库锁。
/// 只有图片文件没写成时仍算存好：图片由库里的原始格式现场生成。记录没存成时不留下刚写的图片
pub fn store_capture_with_image(
    db: &Mutex<Database>,
    images_dir: &Path,
    item: &PyClipboardItem,
    formats: &[(u32, String, Vec<u8>, bool)],
    png: Option<&[u8]>,
    limit: i64,
) -> Result<i64, CaptureFailure> {
    let image = item.image_id.as_deref().zip(png);
    let written = image.map(|(image_id, png)| store_image_file(images_dir, image_id, png));
    let stored = db.lock().store_capture(item, formats, limit);
    stored.map_err(|message| {
        if let (Some((image_id, _)), Some(Ok(true))) = (image, &written) {
            let _ = std::fs::remove_file(image_file(images_dir, image_id));
        }
        let file_disk_full = matches!(&written, Some(Err(e)) if e.kind() == std::io::ErrorKind::StorageFull);
        // SQLITE_FULL 的固定文字
        CaptureFailure { disk_full: file_disk_full || message.contains("database or disk is full"), message }
    })
}

/// 超过阈值的格式数据用 zstd 压缩，返回 (要存的数据, 是否已压缩)；压缩失败时存原始数据
pub fn compress_format(data: Vec<u8>) -> (Vec<u8>, bool) {
    if data.len() <= COMPRESS_THRESHOLD {
        return (data, false);
    }
    match zstd::encode_all(data.as_slice(), 3) {
        Ok(compressed) => (compressed, true),
        Err(_) => (data, false),
    }
}

/// 给旧库补上后来才加的列
fn add_column_if_missing(conn: &Connection, table: &str, column: &str, definition: &str) -> Result<(), String> {
    let exists: bool = conn.query_row(
        "SELECT COUNT(*) > 0 FROM pragma_table_info(?1) WHERE name = ?2",
        params![table, column],
        |row| row.get(0),
    ).map_err(|e| format!("检查表结构失败: {}", e))?;
    if !exists {
        conn.execute(&format!("ALTER TABLE {table} ADD COLUMN {column} {definition}"), [])
            .map_err(|e| format!("升级表结构失败: {}", e))?;
    }
    Ok(())
}

/// 能拖拽排序的一组记录：某个分组里的内容，或全部分组；界面按 column() 升序排列
#[derive(Clone, Copy)]
enum OrderScope {
    GroupItems(i64),
    Groups,
}

impl OrderScope {
    fn table(self) -> &'static str {
        match self {
            Self::GroupItems(_) => "clipboard",
            Self::Groups => "groups",
        }
    }

    fn column(self) -> &'static str {
        match self {
            Self::GroupItems(_) => "group_order",
            Self::Groups => "item_order",
        }
    }

    /// 排到这一组最前或最后用的序号：比现有的最小值小 1000，或比最大值大 1000
    fn edge_expr(self, top: bool) -> String {
        let column = self.column();
        if top {
            format!("COALESCE(MIN({column}), 1000) - 1000")
        } else {
            format!("COALESCE(MAX({column}), 0) + 1000")
        }
    }

    /// 限定在这一组里的条件及其参数
    fn filter(self) -> (&'static str, Vec<i64>) {
        match self {
            Self::GroupItems(group_id) => ("group_id = ?", vec![group_id]),
            Self::Groups => ("1", Vec::new()),
        }
    }
}

/// SQLite 数据库管理
pub struct Database {
    conn: Connection,
    db_path: String,
}

/// 带上 SQLite 的扩展错误码：同是 disk I/O error，共享内存映射、加锁、读写的码不同，排查要靠它
fn open_failed(error: &rusqlite::Error) -> String {
    match error {
        rusqlite::Error::SqliteFailure(failure, _) => format!("打开数据库失败: {error}（SQLite 错误码 {}）", failure.extended_code),
        _ => format!("打开数据库失败: {error}"),
    }
}

/// 读写库文件本身出的错（I/O 错误、打不开文件）；损坏、被占用这类不在内
fn is_file_access_error(error: &rusqlite::Error) -> bool {
    matches!(error, rusqlite::Error::SqliteFailure(failure, _)
        if matches!(failure.code, rusqlite::ErrorCode::SystemIoFailure | rusqlite::ErrorCode::CannotOpen))
}

impl Database {
    /// 创建或打开数据库
    pub fn new(db_path: &str) -> Result<Self, String> {
        let (conn, is_new) = match Self::open_connection(db_path, false) {
            Ok(opened) => opened,
            // WAL 的共享内存文件（-shm）建不起来或映射失败时（网络盘、同步盘、被安全软件占着），库本身常常是好的
            Err(first) if is_file_access_error(&first) => Self::open_as_single_file(db_path)
                .map_err(|second| format!("{}；不用共享内存重试也失败: {second}", open_failed(&first)))?,
            Err(first) => return Err(open_failed(&first)),
        };

        conn.execute(
            "CREATE TABLE IF NOT EXISTS clipboard (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                title TEXT,
                content TEXT NOT NULL,
                html_content TEXT,
                content_type TEXT NOT NULL DEFAULT 'text',
                image_id TEXT,
                thumbnail TEXT,
                item_order INTEGER NOT NULL DEFAULT 0,
                is_pinned INTEGER NOT NULL DEFAULT 0,
                paste_count INTEGER NOT NULL DEFAULT 0,
                source_app TEXT,
                char_count INTEGER,
                group_id INTEGER,
                group_order INTEGER,
                created_at INTEGER NOT NULL,
                updated_at INTEGER NOT NULL
            )",
            [],
        ).map_err(|e| format!("创建表失败: {}", e))?;
        add_column_if_missing(&conn, "clipboard", "title", "TEXT")?;
        // NULL 表示还没判；旧版本写进来的行也是 NULL，每次打开库补判
        add_column_if_missing(&conn, "clipboard", "sub_kind", "TEXT")?;
        // 分组内的顺序，只对 group_id 非空的行有意义
        add_column_if_missing(&conn, "clipboard", "group_order", "INTEGER")?;

        // 一次复制的每个剪贴板格式存一行原始数据，event_id 就是 clipboard.id
        conn.execute(
            "CREATE TABLE IF NOT EXISTS clipboard_formats (
                id          INTEGER PRIMARY KEY AUTOINCREMENT,
                event_id    INTEGER NOT NULL,   -- 关联 clipboard.id
                format_id   INTEGER NOT NULL,   -- Windows CF_* 数字 ID
                format_name TEXT    NOT NULL,   -- 格式名称（CF_UNICODETEXT / PNG / ...）
                data        BLOB,               -- 原始内存数据（允许 NULL / 空，兼容延迟渲染格式）
                compressed  INTEGER NOT NULL DEFAULT 0,  -- 1=zstd压缩，0=原始
                FOREIGN KEY (event_id) REFERENCES clipboard(id) ON DELETE CASCADE
            )",
            [],
        ).map_err(|e| format!("创建 clipboard_formats 表失败: {}", e))?;
        add_column_if_missing(&conn, "clipboard_formats", "compressed", "INTEGER NOT NULL DEFAULT 0")?;

        conn.execute(
            "CREATE TABLE IF NOT EXISTS groups (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                name TEXT NOT NULL UNIQUE,
                color TEXT,
                icon TEXT,
                item_order INTEGER NOT NULL DEFAULT 0,
                created_at INTEGER NOT NULL
            )",
            [],
        ).map_err(|e| format!("创建分组表失败: {}", e))?;
        add_column_if_missing(&conn, "groups", "group_type", "INTEGER NOT NULL DEFAULT 0")?;
        // 筛选分组的条件，FilterRule 的 JSON
        add_column_if_missing(&conn, "groups", "filter_rule", "TEXT")?;

        conn.execute_batch(
            "CREATE INDEX IF NOT EXISTS idx_formats_event ON clipboard_formats(event_id);
             CREATE INDEX IF NOT EXISTS idx_clipboard_order ON clipboard(is_pinned DESC, item_order DESC);
             CREATE INDEX IF NOT EXISTS idx_clipboard_content ON clipboard(content);
             CREATE INDEX IF NOT EXISTS idx_clipboard_group ON clipboard(group_id);
             CREATE INDEX IF NOT EXISTS idx_clipboard_image_id ON clipboard(image_id);
             CREATE INDEX IF NOT EXISTS idx_clipboard_kind_order ON clipboard(content_type, is_pinned DESC, item_order DESC);
             CREATE INDEX IF NOT EXISTS idx_clipboard_sub_kind_order ON clipboard(content_type, sub_kind, is_pinned DESC, item_order DESC);"
        ).map_err(|e| format!("创建索引失败: {}", e))?;
        // 上面两个给按类型取一页用：带上排序列，沿索引取够一页就停。没有索引时要逐行读 content_type，
        // 它排在大文本列之后，每行都要走完溢出页；只按类型建索引，又要先取出该类型的全部记录再排序。
        // 同一次复制的同一格式只存一条，INSERT OR IGNORE 靠它去重。
        // 有这个索引之前的旧库里可能已有重复行，建不起来时照常使用
        let _ = conn.execute(
            "CREATE UNIQUE INDEX IF NOT EXISTS ux_formats_event_format ON clipboard_formats(event_id, format_id)",
            [],
        );

        // 外键必须开，否则 ON DELETE CASCADE 不生效。
        // 页缓存用默认的 2 MB：每次只取一页，库文件本身在系统文件缓存里，调大只会留住写过的页
        conn.execute_batch(
            "PRAGMA foreign_keys = ON;
             PRAGMA synchronous = NORMAL;"
        ).map_err(|e| format!("设置参数失败: {}", e))?;
        // 日志模式记在库文件里，跟着库走：新库用 WAL，已有的库保持原样，由 set_single_file 切换。
        // 这样同步盘上多台电脑共用一个库时，不会各按各的设置来回改
        if is_new {
            let _ = conn.query_row("PRAGMA journal_mode = WAL", [], |row| row.get::<_, String>(0));
        }

        let db = Self {
            conn,
            db_path: db_path.to_string(),
        };
        db.upgrade_filter_groups()?;
        db.fill_group_orders()?;
        db.fill_sub_kinds()?;
        Ok(db)
    }

    /// 打开连接并读一次库。WAL 库的共享内存索引在这第一次读时建立，打不开的错误也在这里出。
    /// exclusive 为真时先设独占锁模式：此时 WAL 的索引放在内存里，不创建也不映射 -shm
    fn open_connection(db_path: &str, exclusive: bool) -> rusqlite::Result<(Connection, bool)> {
        let conn = Connection::open(db_path)?;
        if exclusive {
            conn.execute_batch("PRAGMA locking_mode = EXCLUSIVE")?;
        }
        // 搜索按 Unicode 忽略大小写，SQLite 自带的 LIKE 和 lower() 只认 ASCII；第二个参数由调用方用 fold_needle 转好
        conn.create_scalar_function("contains_folded", 2, FunctionFlags::SQLITE_UTF8 | FunctionFlags::SQLITE_DETERMINISTIC, |ctx| {
            // 借用 SQLite 里的字节，不把每行正文复制成 String
            let ValueRef::Text(text) = ctx.get_raw(0) else { return Ok(false) };
            let needle: String = ctx.get(1)?;
            Ok(contains_folded(text, &needle))
        })?;
        let is_new: bool = conn.query_row("SELECT COUNT(*) = 0 FROM sqlite_master", [], |row| row.get(0))?;
        Ok((conn, is_new))
    }

    /// 不用共享内存打开，并把库转成单文件（DELETE）：-wal 里还没合并的记录写回库文件，-wal 随即删掉。
    /// 转换写在库文件里，之后无论共享内存是否恢复都保持单文件
    fn open_as_single_file(db_path: &str) -> Result<(Connection, bool), String> {
        let fail = |e: rusqlite::Error| e.to_string();
        let (conn, _) = Self::open_connection(db_path, true).map_err(fail)?;
        let mode: String = conn.query_row("PRAGMA journal_mode = DELETE", [], |row| row.get(0)).map_err(fail)?;
        if !mode.eq_ignore_ascii_case("delete") {
            return Err(format!("日志模式仍是 {mode}"));
        }
        // 放掉独占锁：改回普通模式后，下一次读完成时释放
        conn.execute_batch("PRAGMA locking_mode = NORMAL").map_err(fail)?;
        conn.query_row("SELECT COUNT(*) FROM sqlite_master", [], |_| Ok(())).map_err(fail)?;
        // 单文件模式不再用 -shm；留着的多半是同步盘带来的旧文件，删不掉也不影响
        let _ = std::fs::remove_file(format!("{db_path}-shm"));
        Ok((conn, false))
    }

    /// 用这张图片、并且存了原始格式的记录，最新的一条
    pub fn image_item_id(&self, image_id: &str) -> Result<Option<i64>, String> {
        self.conn.query_row(
            "SELECT id FROM clipboard WHERE image_id = ?1 AND content_type = 'image'
             AND EXISTS (SELECT 1 FROM clipboard_formats WHERE event_id = clipboard.id)
             ORDER BY id DESC LIMIT 1",
            params![image_id],
            |row| row.get(0),
        ).optional().map_err(|e| format!("查询图片记录失败: {}", e))
    }

    /// 库是否只用一个文件（非 WAL）：同步盘、备份在运行中拿到的总是完整的一份，代价是每次提交都要刷盘
    pub fn single_file(&self) -> bool {
        self.journal_mode().is_some_and(|mode| mode != "wal")
    }

    /// 在 WAL 和单文件（DELETE）之间切换，切换结果写在库文件里。别的程序开着这个库时切不了，报错且模式不变
    pub fn set_single_file(&self, on: bool) -> Result<(), String> {
        let wanted = if on { "delete" } else { "wal" };
        let fail = |detail: String| format!("切换存储方式失败（数据库可能正被其他程序使用）: {}", detail);
        let mode: String = self.conn
            .query_row(&format!("PRAGMA journal_mode = {wanted}"), [], |row| row.get(0))
            .map_err(|e| fail(e.to_string()))?;
        if mode.eq_ignore_ascii_case(wanted) { Ok(()) } else { Err(fail(mode)) }
    }

    fn journal_mode(&self) -> Option<String> {
        self.conn.query_row("PRAGMA journal_mode", [], |row| row.get::<_, String>(0)).ok()
            .map(|mode| mode.to_ascii_lowercase())
    }

    /// 筛选分组统一成 group_type = FILTER 加规则：开发库里的图片、文件筛选分组和没有规则的文字筛选分组
    fn upgrade_filter_groups(&self) -> Result<(), String> {
        for (group_type, kind) in group_kind::LEGACY_FILTERS {
            self.conn.execute(
                "UPDATE groups SET group_type = ?1, filter_rule = ?2 WHERE group_type = ?3 AND filter_rule IS NULL",
                params![group_kind::FILTER, FilterRule::kind(kind).to_json(), group_type],
            ).map_err(|e| format!("升级筛选分组失败: {}", e))?;
        }
        Ok(())
    }

    /// 没有组内顺序的分组内容按原来的显示顺序补上：有这一列之前的库，以及共用这个库的旧版本加进分组的
    fn fill_group_orders(&self) -> Result<(), String> {
        self.conn.execute("UPDATE clipboard SET group_order = item_order WHERE group_id IS NOT NULL AND group_order IS NULL", [])
            .map(|_| ())
            .map_err(|e| format!("补全分组顺序失败: {}", e))
    }

    /// 补判 sub_kind 为 NULL 的行；判定规则升过版本时先把文本和文件全部置回 NULL 重判。
    /// 取色标记随原始格式存在 clipboard_formats 里，重判时照样认得出
    fn fill_sub_kinds(&self) -> Result<(), String> {
        let fail = |e: rusqlite::Error| format!("补判内容类型失败: {}", e);
        let tx = self.conn.unchecked_transaction().map_err(fail)?;
        let version: i64 = tx.query_row("PRAGMA user_version", [], |row| row.get(0)).map_err(fail)?;
        if version < SUB_KIND_RULES_VERSION {
            tx.execute("UPDATE clipboard SET sub_kind = NULL WHERE content_type IN ('text', 'file')", []).map_err(fail)?;
            tx.execute_batch(&format!("PRAGMA user_version = {SUB_KIND_RULES_VERSION}")).map_err(fail)?;
        }
        tx.execute("UPDATE clipboard SET sub_kind = '' WHERE sub_kind IS NULL AND content_type NOT IN ('text', 'file')", [])
            .map_err(fail)?;
        let pending: Vec<(i64, String, String, bool)> = {
            let mut stmt = tx.prepare(
                "SELECT id, content_type, content,
                        EXISTS(SELECT 1 FROM clipboard_formats f WHERE f.event_id = clipboard.id AND f.format_name = ?1)
                 FROM clipboard WHERE sub_kind IS NULL",
            ).map_err(fail)?;
            let rows = stmt.query_map(params![text_kind::COLOR_MARKER_FORMAT], |row| Ok((row.get(0)?, row.get(1)?, row.get(2)?, row.get(3)?)))
                .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
                .map_err(fail)?;
            rows
        };
        {
            let mut update = tx.prepare("UPDATE clipboard SET sub_kind = ?1 WHERE id = ?2").map_err(fail)?;
            for (id, content_type, content, color_marked) in pending {
                update.execute(params![detect_sub_kind(&content_type, &content, color_marked), id]).map_err(fail)?;
            }
        }
        tx.commit().map_err(fail)
    }

    /// 获取图片存储目录
    pub fn get_images_dir(&self) -> PathBuf {
        let db_dir = std::path::Path::new(&self.db_path).parent()
            .unwrap_or_else(|| std::path::Path::new("."));
        let images_dir = db_dir.join("images");
        let _ = std::fs::create_dir_all(&images_dir);
        images_dir
    }
    
    /// 插入新记录；和已有记录内容相同时只把那条移到最前，返回它的 ID。
    /// 重复复制时来源和子类型跟着这一次走（按来源筛时看的是最近从哪复制的），这次拿不到来源就保留原来的
    pub fn insert_item(&self, item: &PyClipboardItem) -> Result<i64, String> {
        let now = now();
        let sub_kind = sub_kind_of(item);
        if let Some(id) = self.find_duplicate(item)? {
            self.conn.execute(
                &format!(
                    "UPDATE clipboard SET updated_at = ?1, item_order = {TOP_ORDER}, source_app = COALESCE(?2, source_app),
                     sub_kind = ?3 WHERE id = ?4"
                ),
                params![now, &item.source_app, &sub_kind, id],
            ).map_err(|e| format!("更新失败: {}", e))?;
            return Ok(id);
        }

        self.conn.execute(
            &format!(
                "INSERT INTO clipboard (title, content, html_content, content_type, image_id, thumbnail, item_order,
                 is_pinned, paste_count, source_app, char_count, created_at, updated_at, sub_kind)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, {TOP_ORDER}, ?7, ?8, ?9, ?10, ?11, ?11, ?12)"
            ),
            params![
                &item.title,
                &item.content,
                &item.html_content,
                &item.content_type,
                &item.image_id,
                &item.thumbnail,
                item.is_pinned,
                item.paste_count,
                &item.source_app,
                item.content.chars().count() as i64,
                now,
                &sub_kind,
            ],
        ).map_err(|e| format!("插入失败: {}", e))?;
        Ok(self.conn.last_insert_rowid())
    }

    /// 内容相同的已有记录。有标题的是手动收藏的内容，允许重复；
    /// 图片按 image_id 比，文本、文件按内容和 HTML 比
    fn find_duplicate(&self, item: &PyClipboardItem) -> Result<Option<i64>, String> {
        if item.title.is_some() {
            return Ok(None);
        }
        // 图片只认 image_id。解不出单张位图的图片（多图、EMF 等）content 只是
        // "[PNG+CF_DIB 7.9 MB]" 这种描述，两张不同的图很容易撞键；按它查重会走更新分支，
        // 前一条的 clipboard_formats 被替换掉，那张图就再也粘不出来了
        if item.content_type == "image" {
            let Some(image_id) = item.image_id.as_deref() else {
                return Ok(None);
            };
            return self.conn.query_row(
                "SELECT id FROM clipboard WHERE image_id = ?1 AND content_type = 'image' ORDER BY created_at DESC LIMIT 1",
                params![image_id],
                |row| row.get(0),
            )
            .optional()
            .map_err(|e| format!("查重失败: {}", e));
        }
        self.conn.query_row(
            "SELECT id FROM clipboard WHERE content = ?1 AND content_type = ?2 AND html_content IS ?3 AND title IS NULL
             ORDER BY created_at DESC LIMIT 1",
            params![&item.content, &item.content_type, &item.html_content],
            |row| row.get(0),
        )
        .optional()
        .map_err(|e| format!("查重失败: {}", e))
    }

    /// 分页查询；不算总数，调用方按这一页是否取满判断还有没有下一页。ungrouped_only 去掉已加入分组的
    #[allow(clippy::too_many_arguments)]
    pub fn query_items(
        &self,
        offset: i64,
        limit: i64,
        search: Option<String>,
        filter: &FilterRule,
        start_time: Option<i64>,
        end_time: Option<i64>,
        ungrouped_only: bool,
    ) -> Result<Vec<PyClipboardItem>, String> {
        filter.check()?;
        let mut where_clauses = vec![];
        let mut params_vec: Vec<Value> = vec![];

        if ungrouped_only {
            where_clauses.push("group_id IS NULL".to_string());
        }

        // 和分组内一样匹配内容或标题：有标题的条目在列表里显示的就是标题
        if let Some(s) = search.filter(|s| !s.trim().is_empty()) {
            let needle = fold_needle(&s);
            where_clauses.push("(contains_folded(content, ?) OR contains_folded(title, ?))".to_string());
            params_vec.push(Value::from(needle.clone()));
            params_vec.push(Value::from(needle));
        }

        push_filter_conditions(filter, start_time, end_time, &mut where_clauses, &mut params_vec);
        self.query_page(&where_clauses, params_vec, HISTORY_ORDER, offset, limit)
    }

    /// 一个分组里的一页，先按搜索词、类型和时间筛选再分页，顺序同 query_by_group；
    /// 搜索词匹配内容或标题，按 Unicode 忽略大小写
    #[allow(clippy::too_many_arguments)]
    pub fn query_group_items(
        &self,
        group_id: i64,
        offset: i64,
        limit: i64,
        search: Option<String>,
        filter: &FilterRule,
        start_time: Option<i64>,
        end_time: Option<i64>,
    ) -> Result<Vec<PyClipboardItem>, String> {
        filter.check()?;
        let mut where_clauses = vec!["group_id = ?".to_string()];
        let mut params_vec = vec![Value::from(group_id)];

        if let Some(s) = search.filter(|s| !s.trim().is_empty()) {
            let needle = fold_needle(&s);
            where_clauses.push("(contains_folded(content, ?) OR contains_folded(title, ?))".to_string());
            params_vec.push(Value::from(needle.clone()));
            params_vec.push(Value::from(needle));
        }

        push_filter_conditions(filter, start_time, end_time, &mut where_clauses, &mut params_vec);
        self.query_page(&where_clauses, params_vec, GROUP_ORDER, offset, limit)
    }

    fn query_page(&self, where_clauses: &[String], mut params_vec: Vec<Value>, order: &str, offset: i64, limit: i64)
        -> Result<Vec<PyClipboardItem>, String> {
        let where_clause = if where_clauses.is_empty() {
            String::new()
        } else {
            format!("WHERE {}", where_clauses.join(" AND "))
        };

        let mut stmt = self.conn.prepare(&format!(
            "SELECT {ITEM_COLUMNS} FROM clipboard {where_clause} {order} LIMIT ? OFFSET ?"
        )).map_err(|e| format!("准备查询失败: {}", e))?;
        params_vec.push(Value::from(limit));
        params_vec.push(Value::from(offset));
        stmt.query_map(params_from_iter(params_vec.iter()), item_from_row)
            .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
            .map_err(|e| format!("查询失败: {}", e))
    }

    /// 出现过的来源应用及条数，按条数从多到少；本程序的几种 exe 合并成 OWN_APP
    pub fn source_apps(&self) -> Result<Vec<(String, i64)>, String> {
        let mut stmt = self.conn.prepare(
            "SELECT CASE WHEN source_app LIKE 'jietuba%' THEN ?1 ELSE source_app END AS app, COUNT(*) AS n
             FROM clipboard WHERE source_app IS NOT NULL AND source_app != ''
             GROUP BY app COLLATE NOCASE ORDER BY n DESC, app COLLATE NOCASE",
        ).map_err(|e| format!("查询来源失败: {}", e))?;
        stmt.query_map(params![group_kind::OWN_APP], |row| Ok((row.get(0)?, row.get(1)?)))
            .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
            .map_err(|e| format!("查询来源失败: {}", e))
    }

    /// 获取总记录数
    pub fn get_count(&self) -> Result<i64, String> {
        self.conn.query_row("SELECT COUNT(*) FROM clipboard", [], |row| row.get(0))
            .map_err(|e| format!("查询失败: {}", e))
    }

    /// 根据 ID 获取记录
    pub fn get_item_by_id(&self, id: i64) -> Result<Option<PyClipboardItem>, String> {
        self.conn.query_row(&format!("SELECT {ITEM_COLUMNS} FROM clipboard WHERE id = ?"), params![id], item_from_row)
            .optional()
            .map_err(|e| format!("查询失败: {}", e))
    }

    /// 删除记录及其图片文件
    pub fn delete_item(&self, id: i64) -> Result<(), String> {
        let image_ids = self.image_ids("SELECT image_id FROM clipboard WHERE id = ?", params![id])?;
        self.conn.execute("DELETE FROM clipboard WHERE id = ?", params![id])
            .map_err(|e| format!("删除失败: {}", e))?;
        self.remove_image_files(image_ids);
        Ok(())
    }

    /// 清空记录
    ///
    /// Args:
    ///     keep_grouped: true = 保留已加入分组的条目（只删历史区），false = 删除全部
    pub fn clear_all(&self, keep_grouped: bool) -> Result<(), String> {
        self.clear_where(if keep_grouped { Some("group_id IS NULL") } else { None }, true)
    }

    /// 清理没有置顶、也没有加入分组的条目；置顶和分组里的内容都保留
    ///
    /// Args:
    ///     vacuum: true = 删完整理数据库文件、立即回收磁盘空间；
    ///             false = 只删行，空间留在库里供后续写入复用。
    ///             VACUUM 的耗时跟留下的数据量成正比，只为让条目不再显示时传 false
    pub fn clear_unpinned_ungrouped(&self, vacuum: bool) -> Result<(), String> {
        self.clear_where(Some(UNPROTECTED), vacuum)
    }

    /// 删除满足条件的记录及其图片文件，None 表示全部；vacuum 为 true 时再回收空间。
    /// condition 直接拼进 SQL，只能传本文件里的常量。
    fn clear_where(&self, condition: Option<&str>, vacuum: bool) -> Result<(), String> {
        let filter = condition.map(|cond| format!("WHERE {cond}")).unwrap_or_default();
        let image_ids = self.image_ids(&format!("SELECT image_id FROM clipboard {filter}"), [])?;
        // ON DELETE CASCADE 连带删掉 clipboard_formats
        self.conn.execute(&format!("DELETE FROM clipboard {filter}"), [])
            .map_err(|e| format!("清空失败: {}", e))?;
        self.remove_image_files(image_ids);

        if vacuum {
            // WAL 模式下 VACUUM 整理出的新内容先写进 WAL，要等 checkpoint 合并回主库，库文件才变小
            self.conn.execute_batch("VACUUM;")
                .map_err(|e| format!("VACUUM 失败: {}", e))?;
            let _ = self.conn.execute_batch("PRAGMA wal_checkpoint(TRUNCATE);");
        }

        Ok(())
    }

    /// 这条查询选出的 image_id，去掉空值
    fn image_ids(&self, sql: &str, args: impl rusqlite::Params) -> Result<Vec<String>, String> {
        let mut stmt = self.conn.prepare(sql)
            .map_err(|e| format!("准备查询失败: {}", e))?;
        let ids = stmt.query_map(args, |row| row.get::<_, Option<String>>(0))
            .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
            .map_err(|e| format!("查询失败: {}", e))?;
        Ok(ids.into_iter().flatten().filter(|id| !id.is_empty()).collect())
    }

    /// 删掉图片文件。只在记录删除成功之后调用，否则删记录失败时会留下图片已经没了的记录。
    /// 文件已经不在时不算错
    fn remove_image_files(&self, image_ids: Vec<String>) {
        let images_dir = self.get_images_dir();
        for image_id in image_ids {
            let _ = std::fs::remove_file(image_file(&images_dir, &image_id));
        }
    }

    /// 切换置顶状态
    pub fn toggle_pin(&self, id: i64) -> Result<bool, String> {
        let current: i64 = self.conn.query_row(
            "SELECT is_pinned FROM clipboard WHERE id = ?",
            params![id],
            |row| row.get(0)
        ).map_err(|e| format!("查询失败: {}", e))?;

        let new_state = if current == 0 { 1 } else { 0 };

        self.conn.execute(
            "UPDATE clipboard SET is_pinned = ?, updated_at = ? WHERE id = ?",
            params![new_state, now(), id]
        ).map_err(|e| format!("更新失败: {}", e))?;

        Ok(new_state == 1)
    }

    // ==================== 分组功能 ====================

    /// 创建分组，排在最后
    pub fn create_group(
        &self,
        name: &str,
        color: Option<&str>,
        icon: Option<&str>,
        group_type: i64,
        filter_rule: Option<&FilterRule>,
    ) -> Result<i64, String> {
        let rule = Self::stored_rule(group_type, filter_rule)?;
        self.conn.execute(
            "INSERT INTO groups (name, color, icon, item_order, created_at, group_type, filter_rule)
             VALUES (?1, ?2, ?3, (SELECT COALESCE(MAX(item_order), 0) + 1000 FROM groups), ?4, ?5, ?6)",
            params![name, color, icon, now(), group_type, rule],
        ).map_err(|e| format!("创建分组失败: {}", e))?;

        Ok(self.conn.last_insert_rowid())
    }

    /// 获取所有分组；规则读不出来的筛选分组 filter_rule 为 None，显示为空
    pub fn get_groups(&self) -> Result<Vec<PyGroup>, String> {
        let mut stmt = self.conn.prepare(
            "SELECT id, name, color, icon, item_order, created_at, group_type, filter_rule FROM groups ORDER BY item_order ASC"
        ).map_err(|e| format!("查询分组失败: {}", e))?;

        stmt.query_map([], |row| {
            let group_type: i64 = row.get(6)?;
            let rule: Option<String> = row.get(7)?;
            Ok(PyGroup {
                id: row.get(0)?,
                name: row.get(1)?,
                color: row.get(2)?,
                icon: row.get(3)?,
                item_order: row.get(4)?,
                created_at: row.get(5)?,
                group_type,
                filter_rule: rule.filter(|_| group_type == group_kind::FILTER).and_then(|rule| FilterRule::parse(&rule).ok()),
            })
        })
        .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
        .map_err(|e| format!("查询分组失败: {}", e))
    }

    /// 分组里有几条内容，以及别的哪些分组放得下它的全部内容（按分组顺序）：删除分组时可以选的去处
    pub fn group_contents(&self, id: i64) -> Result<(i64, Vec<i64>), String> {
        let kinds: Vec<(String, String, i64)> = self.conn
            .prepare("SELECT content_type, COALESCE(sub_kind, ''), COUNT(*) FROM clipboard WHERE group_id = ? GROUP BY 1, 2")
            .and_then(|mut stmt| stmt.query_map(params![id], |row| Ok((row.get(0)?, row.get(1)?, row.get(2)?)))?.collect())
            .map_err(|e| format!("读取分组内容失败: {}", e))?;
        let targets = self.get_groups()?.into_iter()
            .filter(|group| group.id != id && kinds.iter().all(|(content_type, sub_kind, _)| group_kind::accepts(group.group_type, content_type, sub_kind)))
            .map(|group| group.id)
            .collect();
        Ok((kinds.iter().map(|(_, _, count)| count).sum(), targets))
    }

    /// 删除分组，里面的内容按原来的先后移到 move_to 分组，at_top 的含义同 move_items_to_group；
    /// move_to 为 None 时回到历史区。目标分组放不下其中任何一条时什么都不改并报错
    pub fn delete_group(&self, id: i64, move_to: Option<i64>, at_top: bool) -> Result<(), String> {
        let tx = self.conn.unchecked_transaction()
            .map_err(|e| format!("删除分组失败: {}", e))?;
        let ids: Vec<i64> = tx.prepare("SELECT id FROM clipboard WHERE group_id = ? ORDER BY group_order ASC")
            .and_then(|mut stmt| stmt.query_map(params![id], |row| row.get(0))?.collect())
            .map_err(|e| format!("读取分组内容失败: {}", e))?;
        if let Some(target) = move_to {
            if target == id {
                return Err("不能把内容移到要删除的分组".to_string());
            }
            join_group(&tx, &ids, target, at_top)?;
        } else {
            tx.execute(
                "UPDATE clipboard SET group_id = NULL, group_order = NULL WHERE group_id = ?",
                params![id],
            ).map_err(|e| format!("更新项目失败: {}", e))?;
            raise_to_top(&tx, &ids).map_err(|e| format!("更新项目失败: {}", e))?;
        }
        tx.execute("DELETE FROM groups WHERE id = ?", params![id])
            .map_err(|e| format!("删除分组失败: {}", e))?;
        tx.commit().map_err(|e| format!("删除分组失败: {}", e))
    }

    /// 重命名分组
    pub fn rename_group(&self, id: i64, name: &str) -> Result<(), String> {
        self.conn.execute(
            "UPDATE groups SET name = ? WHERE id = ?",
            params![name, id],
        ).map_err(|e| format!("重命名分组失败: {}", e))?;
        Ok(())
    }

    /// 校验分组类型和规则，返回要存的规则：筛选分组必须有合法规则，其他分组不存规则
    fn stored_rule(group_type: i64, filter_rule: Option<&FilterRule>) -> Result<Option<String>, String> {
        if !group_kind::is_known(group_type) {
            return Err(format!("未知的分组类型: {group_type}"));
        }
        if group_type != group_kind::FILTER {
            return Ok(None);
        }
        let rule = filter_rule.ok_or("筛选分组缺少筛选规则")?;
        rule.check()?;
        if rule.is_empty() {
            return Err("筛选规则至少要有一项条件".to_string());
        }
        Ok(Some(rule.to_json()))
    }

    /// 更新分组（名称、颜色、图标、类型、筛选规则）
    ///
    /// 筛选分组不存内容，所以里面还有内容的分组不能改成筛选分组；
    /// 内容自动移出的话会失去分组的清理保护，只能让用户先处理
    pub fn update_group(
        &self,
        id: i64,
        name: &str,
        color: Option<&str>,
        icon: Option<&str>,
        group_type: i64,
        filter_rule: Option<&FilterRule>,
    ) -> Result<(), String> {
        let rule = Self::stored_rule(group_type, filter_rule)?;
        if group_type == group_kind::FILTER {
            let members: i64 = self.conn
                .query_row("SELECT COUNT(*) FROM clipboard WHERE group_id = ?", params![id], |row| row.get(0))
                .map_err(|e| format!("更新分组失败: {}", e))?;
            if members > 0 {
                return Err("分组里还有内容，不能改成筛选分组".to_string());
            }
        }
        self.conn.execute(
            "UPDATE groups SET name = ?, color = ?, icon = ?, group_type = ?, filter_rule = ? WHERE id = ?",
            params![name, color, icon, group_type, rule, id],
        ).map_err(|e| format!("更新分组失败: {}", e))?;
        Ok(())
    }

    /// 把几条记录按传入的先后整块加入分组，at_top 决定这一块排在组内最前还是最后（置顶的仍在上面）；
    /// 已在这个分组里的不挪位置，不存在的跳过，group_id 为 None 时移出分组。
    /// 目标分组不接受其中任何一条时一条也不动并报错
    pub fn move_items_to_group(&self, ids: &[i64], group_id: Option<i64>, at_top: bool) -> Result<(), String> {
        let failed = |e: rusqlite::Error| format!("移动到分组失败: {}", e);
        let tx = self.conn.unchecked_transaction().map_err(failed)?;
        let Some(group_id) = group_id else {
            let now = now();
            let mut left = Vec::with_capacity(ids.len());
            for id in ids {
                let changed = tx
                    .execute(
                        "UPDATE clipboard SET group_id = NULL, group_order = NULL, updated_at = ? WHERE id = ? AND group_id IS NOT NULL",
                        params![now, id],
                    )
                    .map_err(failed)?;
                if changed > 0 {
                    left.push(*id);
                }
            }
            raise_to_top(&tx, &left).map_err(failed)?;
            return tx.commit().map_err(failed);
        };
        join_group(&tx, ids, group_id, at_top)?;
        tx.commit().map_err(failed)
    }

    /// 按分组查询，group_id 为 None 时查未分组的（按复制先后）
    pub fn query_by_group(&self, group_id: Option<i64>, offset: i64, limit: i64) -> Result<Vec<PyClipboardItem>, String> {
        // IS 对 NULL 也成立，有分组、未分组走同一条语句
        let order = if group_id.is_some() { GROUP_ORDER } else { UNGROUPED_ORDER };
        let mut stmt = self.conn.prepare(&format!(
            "SELECT {ITEM_COLUMNS} FROM clipboard WHERE group_id IS ?1 {order} LIMIT ?2 OFFSET ?3"
        )).map_err(|e| format!("准备查询失败: {}", e))?;
        stmt.query_map(params![group_id, limit, offset], item_from_row)
            .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
            .map_err(|e| format!("查询失败: {}", e))
    }

    /// 增加粘贴次数，返回新的次数；记录不存在时返回 0
    pub fn increment_paste_count(&self, id: i64) -> Result<i64, String> {
        self.conn.query_row(
            "UPDATE clipboard SET paste_count = paste_count + 1, updated_at = ?1 WHERE id = ?2 RETURNING paste_count",
            params![now(), id],
            |row| row.get(0),
        )
        .optional()
        .map(|count| count.unwrap_or(0))
        .map_err(|e| format!("更新粘贴次数失败: {}", e))
    }

    /// 将某项移到最前
    pub fn move_item_to_top(&self, id: i64) -> Result<(), String> {
        self.conn.execute(
            &format!("UPDATE clipboard SET item_order = {TOP_ORDER}, updated_at = ? WHERE id = ?"),
            params![now(), id],
        ).map_err(|e| format!("移动到最前失败: {}", e))?;
        Ok(())
    }

    /// 把几条记录一起移到最前，彼此的先后不变
    pub fn move_items_to_top(&self, ids: &[i64]) -> Result<(), String> {
        let failed = |e: rusqlite::Error| format!("移动到最前失败: {}", e);
        let tx = self.conn.unchecked_transaction().map_err(failed)?;
        raise_to_top(&tx, ids).map_err(failed)?;
        let now = now();
        for id in ids {
            tx.execute("UPDATE clipboard SET updated_at = ? WHERE id = ?", params![now, id]).map_err(failed)?;
        }
        tx.commit().map_err(failed)
    }

    /// 在分组内拖拽排序：放到 before_id（界面上方）和 after_id（界面下方）之间，
    /// None 表示移到最前或最后
    pub fn move_item_between(&self, id: i64, before_id: Option<i64>, after_id: Option<i64>) -> Result<(), String> {
        // 只有分组内的内容按这套顺序排
        let group_id: Option<i64> = self.conn.query_row(
            "SELECT group_id FROM clipboard WHERE id = ?",
            params![id],
            |row| row.get(0),
        ).optional().map_err(|e| format!("移动失败: {}", e))?.flatten();
        let Some(group_id) = group_id else {
            return Err("只能在分组内移动内容".to_string());
        };
        self.move_between(OrderScope::GroupItems(group_id), id, before_id, after_id)
    }

    /// 拖拽排序分组，参数含义同 move_item_between
    pub fn move_group_between(&self, id: i64, before_id: Option<i64>, after_id: Option<i64>) -> Result<(), String> {
        self.move_between(OrderScope::Groups, id, before_id, after_id)
    }

    /// 取上下两个邻居序号的中间值。邻居为 None 或已不存在时贴着这一组的顶端或末端放；
    /// 间隔不够时整组重新编号再放一次
    fn move_between(&self, scope: OrderScope, id: i64, before_id: Option<i64>, after_id: Option<i64>) -> Result<(), String> {
        for attempt in 0..2 {
            let upper = match self.order_of(scope, before_id)? {
                Some(order) => order,
                None => self.edge_order(scope, true)?,
            };
            let lower = match self.order_of(scope, after_id)? {
                Some(order) => order,
                None => self.edge_order(scope, false)?,
            };
            if lower.saturating_sub(upper) >= 10 {
                return self.set_order(scope, id, upper + (lower - upper) / 2);
            }
            if attempt == 0 {
                self.reindex(scope)?;
            }
        }
        Err("移动失败：上方那项排在下方那项后面".to_string())
    }

    fn order_of(&self, scope: OrderScope, id: Option<i64>) -> Result<Option<i64>, String> {
        let Some(id) = id else {
            return Ok(None);
        };
        self.conn.query_row(
            &format!("SELECT {} FROM {} WHERE id = ?", scope.column(), scope.table()),
            params![id],
            |row| row.get::<_, Option<i64>>(0),
        ).optional().map(Option::flatten).map_err(|e| format!("读取排序失败: {}", e))
    }

    fn edge_order(&self, scope: OrderScope, top: bool) -> Result<i64, String> {
        let (filter, args) = scope.filter();
        self.conn.query_row(
            &format!("SELECT {} FROM {} WHERE {filter}", scope.edge_expr(top), scope.table()),
            params_from_iter(args),
            |row| row.get(0),
        ).map_err(|e| format!("读取排序失败: {}", e))
    }

    fn set_order(&self, scope: OrderScope, id: i64, order: i64) -> Result<(), String> {
        match scope {
            OrderScope::GroupItems(_) => self.conn.execute(
                "UPDATE clipboard SET group_order = ?, updated_at = ? WHERE id = ?",
                params![order, now(), id],
            ),
            OrderScope::Groups => self.conn.execute(
                "UPDATE groups SET item_order = ? WHERE id = ?",
                params![order, id],
            ),
        }.map(|_| ()).map_err(|e| format!("移动失败: {}", e))
    }

    /// 按当前顺序重新编号为 1000, 2000, 3000, ...
    fn reindex(&self, scope: OrderScope) -> Result<(), String> {
        let (filter, args) = scope.filter();
        let tx = self.conn.unchecked_transaction()
            .map_err(|e| format!("重新编号失败: {}", e))?;
        let ids: Vec<i64> = {
            let mut stmt = tx.prepare(&format!("SELECT id FROM {} WHERE {filter} ORDER BY {} ASC", scope.table(), scope.column()))
                .map_err(|e| format!("重新编号失败: {}", e))?;
            stmt.query_map(params_from_iter(args), |row| row.get(0))
                .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
                .map_err(|e| format!("重新编号失败: {}", e))?
        };
        let update = format!("UPDATE {} SET {} = ? WHERE id = ?", scope.table(), scope.column());
        for (index, id) in ids.iter().enumerate() {
            tx.execute(&update, params![(index as i64 + 1) * 1000, id])
                .map_err(|e| format!("重新编号失败: {}", e))?;
        }
        tx.commit().map_err(|e| format!("重新编号失败: {}", e))
    }

    /// 更新内容项（标题和内容）
    ///
    /// 内容变化时一并清掉 html_content 和原始格式：粘贴优先按原始格式还原，
    /// 留着会粘出编辑前的内容。只改标题时保留，避免无谓丢失富文本。
    pub fn update_item(&self, id: i64, title: Option<&str>, content: &str) -> Result<(), String> {
        let now = now();
        let content_changed = match self.conn.query_row(
            "SELECT content FROM clipboard WHERE id = ?",
            params![id],
            |row| row.get::<_, String>(0),
        ) {
            Ok(old) => old != content,
            Err(rusqlite::Error::QueryReturnedNoRows) => return Ok(()),
            Err(e) => return Err(format!("更新内容失败: {}", e)),
        };

        if !content_changed {
            self.conn.execute(
                "UPDATE clipboard SET title = ?, updated_at = ? WHERE id = ?",
                params![title, now, id],
            ).map_err(|e| format!("更新内容失败: {}", e))?;
            return Ok(());
        }

        let tx = self.conn.unchecked_transaction()
            .map_err(|e| format!("更新内容失败: {}", e))?;
        // 原始格式连同取色标记一起删了，子类型只按新内容重判
        tx.execute(
            "UPDATE clipboard SET title = ?, content = ?, html_content = NULL, char_count = ?, updated_at = ?,
             sub_kind = CASE content_type WHEN 'text' THEN ? WHEN 'file' THEN ? ELSE sub_kind END WHERE id = ?",
            params![
                title,
                content,
                content.chars().count() as i64,
                now,
                detect_sub_kind("text", content, false),
                detect_sub_kind("file", content, false),
                id
            ],
        ).map_err(|e| format!("更新内容失败: {}", e))?;
        tx.execute(
            "DELETE FROM clipboard_formats WHERE event_id = ?",
            params![id],
        ).map_err(|e| format!("删除 formats 失败: {}", e))?;
        tx.commit().map_err(|e| format!("更新内容失败: {}", e))?;
        Ok(())
    }

    // ==================== 原始格式存取 ====================

    /// 保存一批原始剪贴板格式数据，关联到 event_id（即 clipboard.id）；超过阈值的在这里压缩
    pub fn insert_formats(&self, event_id: i64, formats: &[(u32, String, Vec<u8>)]) -> Result<(), String> {
        for (format_id, format_name, data) in formats {
            let (data, compressed) = compress_format(data.clone());
            self.conn.execute(
                "INSERT OR IGNORE INTO clipboard_formats (event_id, format_id, format_name, data, compressed)
                 VALUES (?1, ?2, ?3, ?4, ?5)",
                params![event_id, *format_id as i64, format_name, data, compressed],
            ).map_err(|e| format!("插入 format 失败: {}", e))?;
        }
        Ok(())
    }

    /// 用监听线程抓到的格式整组替换这条记录原有的格式（数据已按需压缩）
    ///
    /// 去重会把同样内容的复制并到旧记录上，而同样的文字在不同来源里可能带着
    /// 不同的富文本或公式，粘贴应还原最近这次复制，所以旧格式不能留。
    /// formats: (format_id, format_name, data, is_compressed)
    pub fn replace_formats(
        &self,
        event_id: i64,
        formats: &[(u32, String, Vec<u8>, bool)],
    ) -> Result<(), String> {
        let tx = self.conn.unchecked_transaction()
            .map_err(|e| format!("替换 formats 失败: {}", e))?;
        self.write_formats(event_id, formats)?;
        tx.commit().map_err(|e| format!("替换 formats 失败: {}", e))
    }

    fn write_formats(&self, event_id: i64, formats: &[(u32, String, Vec<u8>, bool)]) -> Result<(), String> {
        self.conn.execute(
            "DELETE FROM clipboard_formats WHERE event_id = ?",
            params![event_id],
        ).map_err(|e| format!("删除 formats 失败: {}", e))?;
        for (format_id, format_name, data, is_compressed) in formats {
            self.conn.execute(
                "INSERT OR IGNORE INTO clipboard_formats (event_id, format_id, format_name, data, compressed)
                 VALUES (?1, ?2, ?3, ?4, ?5)",
                params![event_id, *format_id as i64, format_name, data, is_compressed],
            ).map_err(|e| format!("插入 format 失败: {}", e))?;
        }
        Ok(())
    }

    /// 存一次复制：记录、格式和超出 limit 的清理在一个事务里，只提交一次。
    /// 记录或格式写失败整条回滚；清理失败不影响这条记录。被清掉的图片文件在提交之后才删
    pub fn store_capture(
        &self,
        item: &PyClipboardItem,
        formats: &[(u32, String, Vec<u8>, bool)],
        limit: i64,
    ) -> Result<i64, String> {
        let tx = self.conn.unchecked_transaction()
            .map_err(|e| format!("保存失败: {}", e))?;
        let id = self.insert_item(item)?;
        self.write_formats(id, formats)?;
        let removed_images = self.delete_old_items(limit).map(|(_, ids)| ids).unwrap_or_default();
        tx.commit().map_err(|e| format!("保存失败: {}", e))?;
        self.remove_image_files(removed_images);
        Ok(id)
    }

    /// 读取某个 event 的所有原始格式数据，压缩过的解压后返回；数据为 NULL 的读成空。
    /// 解压失败时报错，不把压缩数据当原文返回
    /// 返回 Vec<(format_id, format_name, data)>
    pub fn get_formats(&self, event_id: i64) -> Result<Vec<(u32, String, Vec<u8>)>, String> {
        let mut stmt = self.conn.prepare(
            "SELECT format_id, format_name, data, compressed FROM clipboard_formats WHERE event_id = ? ORDER BY format_id ASC"
        ).map_err(|e| format!("准备查询 formats 失败: {}", e))?;

        let rows = stmt.query_map(params![event_id], |row| {
            Ok((
                row.get::<_, i64>(0)? as u32,
                row.get::<_, String>(1)?,
                row.get::<_, Option<Vec<u8>>>(2)?.unwrap_or_default(),
                row.get::<_, bool>(3)?,
            ))
        })
        .and_then(|rows| rows.collect::<rusqlite::Result<Vec<_>>>())
        .map_err(|e| format!("查询 formats 失败: {}", e))?;

        rows.into_iter()
            .map(|(format_id, format_name, data, compressed)| {
                if !compressed {
                    return Ok((format_id, format_name, data));
                }
                match zstd::decode_all(data.as_slice()) {
                    Ok(decoded) => Ok((format_id, format_name, decoded)),
                    Err(e) => Err(format!("解压 {} 失败: {}", format_name, e)),
                }
            })
            .collect()
    }

    /// 清理超出限制的旧记录
    ///
    /// 保留置顶项和分组内容，只删除非置顶、非分组的旧记录
    ///
    /// Args:
    ///     limit: 保留的最大记录数
    ///
    /// Returns:
    ///     删除的记录数
    pub fn cleanup_old_items(&self, limit: i64) -> Result<i64, String> {
        let (deleted, image_ids) = self.delete_old_items(limit)?;
        self.remove_image_files(image_ids);
        Ok(deleted)
    }

    /// 删掉超出 limit 的记录，返回删除条数和它们的图片 id，图片文件由调用方删
    fn delete_old_items(&self, limit: i64) -> Result<(i64, Vec<String>), String> {
        if limit <= 0 {
            return Ok((0, Vec::new()));
        }

        // 只数历史区（未分组）的记录
        let total: i64 = self.conn.query_row(
            "SELECT COUNT(*) FROM clipboard WHERE group_id IS NULL",
            [],
            |row| row.get(0)
        ).map_err(|e| format!("查询失败: {}", e))?;
        if total <= limit {
            return Ok((0, Vec::new()));
        }

        // 按 item_order 升序取最旧的；查图片和删除用同一个条件，只删这些记录的图片
        let oldest = format!("SELECT id FROM clipboard WHERE {UNPROTECTED} ORDER BY item_order ASC LIMIT ?1");
        let to_delete = total - limit;
        let image_ids = self.image_ids(&format!("SELECT image_id FROM clipboard WHERE id IN ({oldest})"), params![to_delete])?;
        let deleted = self.conn.execute(&format!("DELETE FROM clipboard WHERE id IN ({oldest})"), params![to_delete])
            .map_err(|e| format!("清理失败: {}", e))?;
        Ok((deleted as i64, image_ids))
    }
}

#[cfg(test)]
mod update_item_tests {
    use super::Database;
    use crate::types::PyClipboardItem;

    fn db_with_captured_text(text: &str) -> (Database, i64) {
        let db = Database::new(":memory:").unwrap();
        let mut item = PyClipboardItem::new(0, text.to_string(), "text".to_string());
        item.html_content = Some(format!("<b>{}</b>", text));
        let id = db.insert_item(&item).unwrap();
        let raw: Vec<u8> = format!("{}\0", text).encode_utf16().flat_map(u16::to_le_bytes).collect();
        db.insert_formats(id, &[(13, "CF_UNICODETEXT".to_string(), raw)]).unwrap();
        (db, id)
    }

    #[test]
    fn editing_content_drops_stale_formats_and_html() {
        let (db, id) = db_with_captured_text("旧内容");
        db.update_item(id, None, "新内容").unwrap();

        let item = db.get_item_by_id(id).unwrap().unwrap();
        assert_eq!(item.content, "新内容");
        assert_eq!(item.html_content, None);
        assert_eq!(item.char_count, Some(3));
        assert!(db.get_formats(id).unwrap().is_empty());
    }

    #[test]
    fn editing_only_title_keeps_rich_formats() {
        let (db, id) = db_with_captured_text("内容");
        db.update_item(id, Some("标题"), "内容").unwrap();

        let item = db.get_item_by_id(id).unwrap().unwrap();
        assert_eq!(item.title.as_deref(), Some("标题"));
        assert_eq!(item.html_content.as_deref(), Some("<b>内容</b>"));
        assert_eq!(db.get_formats(id).unwrap().len(), 1);
    }

    #[test]
    fn updating_missing_item_is_a_no_op() {
        let db = Database::new(":memory:").unwrap();
        assert!(db.update_item(42, None, "x").is_ok());
    }

    #[test]
    fn a_repeated_copy_replaces_the_stored_formats() {
        let (db, id) = db_with_captured_text("20");
        let formula = b"<Cell ss:Formula=\"=A1*2\"/>".to_vec();
        db.replace_formats(id, &[(50042, "XML Spreadsheet".to_string(), formula, false)]).unwrap();
        assert_eq!(db.get_formats(id).unwrap().len(), 1);

        // 同样的文字再复制一次（去重落到同一条记录），这次没有公式
        let text: Vec<u8> = "20\0".encode_utf16().flat_map(u16::to_le_bytes).collect();
        db.replace_formats(id, &[(13, "CF_UNICODETEXT".to_string(), text, false)]).unwrap();
        let names: Vec<String> = db.get_formats(id).unwrap().into_iter().map(|(_, n, _)| n).collect();
        assert_eq!(names, vec!["CF_UNICODETEXT".to_string()]);
    }

    #[test]
    fn undecodable_images_never_share_a_row() {
        let db = Database::new(":memory:").unwrap();
        let image = |image_id: Option<&str>| {
            let mut item = PyClipboardItem::new(0, "[PNG+CF_DIB 7.9 MB]".to_string(), "image".to_string());
            item.image_id = image_id.map(str::to_string);
            item
        };
        // 解不出单张位图时 image_id 为空，content 只是格式与大小的概述：两张不同的图撞键也不能合并
        let first = db.insert_item(&image(None)).unwrap();
        let second = db.insert_item(&image(None)).unwrap();
        assert_ne!(first, second);

        // 有 image_id 的图片照旧按它去重，content 不同也算同一条
        let keyed = db.insert_item(&image(Some("abc"))).unwrap();
        assert_eq!(db.insert_item(&image(Some("abc"))).unwrap(), keyed);
    }
}

#[cfg(test)]
mod maintenance_tests {
    use super::{image_file, store_capture_with_image, store_image_file, Database, OrderScope};
    use parking_lot::Mutex;
    use crate::group_kind::{self, FilterRule};
    use crate::types::PyClipboardItem;

    fn add(db: &Database, text: &str) -> i64 {
        db.insert_item(&PyClipboardItem::new(0, text.to_string(), "text".to_string())).unwrap()
    }

    fn search(db: &Database, keyword: &str) -> Vec<String> {
        let mut found: Vec<String> = db.query_items(0, 50, Some(keyword.to_string()), &FilterRule::default(), None, None, false)
            .unwrap().into_iter().map(|item| item.content).collect();
        found.sort();
        found
    }

    #[test]
    fn history_search_matches_the_title_the_row_shows() {
        let db = Database::new(":memory:").unwrap();
        let mut item = PyClipboardItem::new(0, "ssh deploy@10.0.0.5".to_string(), "text".to_string());
        item.title = Some("Production server".to_string());
        db.insert_item(&item).unwrap();
        add(&db, "unrelated");
        assert_eq!(search(&db, "production"), vec!["ssh deploy@10.0.0.5"]);
        assert_eq!(search(&db, "deploy"), vec!["ssh deploy@10.0.0.5"]);
        assert_eq!(search(&db, "unrelated"), vec!["unrelated"]);
    }

    #[test]
    fn search_matches_percent_and_underscore_literally() {
        let db = Database::new(":memory:").unwrap();
        for text in ["50%", "5000", "a_b", "axb", r"C:\temp"] {
            add(&db, text);
        }
        assert_eq!(search(&db, "50%"), vec!["50%"]);
        assert_eq!(search(&db, "a_b"), vec!["a_b"]);
        assert_eq!(search(&db, r"\t"), vec![r"C:\temp"]);
    }

    #[test]
    fn history_search_ignores_case_beyond_ascii() {
        let db = Database::new(":memory:").unwrap();
        for text in ["École 50%", "ПРИВЕТ мир", "截图工具", "Apple pie", "plain", "ΟΔΟΣ", "İstanbul"] {
            add(&db, text);
        }
        assert_eq!(search(&db, "ÉCOLE"), vec!["École 50%"]);
        assert_eq!(search(&db, "привет"), vec!["ПРИВЕТ мир"]);
        assert_eq!(search(&db, "工具"), vec!["截图工具"]);
        assert_eq!(search(&db, "APPLE"), vec!["Apple pie"]);
        assert!(search(&db, "工具箱").is_empty());
        // 词尾的 Σ 和逐字转出的 σ 是同一个字；İ 转小写是 i 加一个附加点
        assert_eq!(search(&db, "ΟΔΟΣ"), vec!["ΟΔΟΣ"]);
        assert_eq!(search(&db, "οδος"), vec!["ΟΔΟΣ"]);
        assert_eq!(search(&db, "İstanbul"), vec!["İstanbul"]);
    }

    #[test]
    fn folded_contains_takes_each_path() {
        for (text, needle, expected) in [
            ("Hello World", "world", true),
            ("Hello World", "worlds", false),
            // The first candidate fails, a later one matches.
            ("aaab", "aab", true),
            ("ab", "abc", false),
            ("abc", "", true),
            ("Ééx", "éx", true),
            ("价格 CAFÉ", "café", true),
            ("CAFE", "café", false),
            ("截图工具", "工具", true),
            ("截图工具", "工具箱", false),
            // Candidates whose lowercase starts with the first character but are not its uppercase.
            ("ǅemal", "ǆemal", true),
            ("İstanbul", "i\u{307}stanbul", true),
            ("ΟΔΟΣ", "οδοσ", true),
            ("οδος", "οδοσ", true),
        ] {
            assert_eq!(super::contains_folded(text.as_bytes(), needle), expected, "{text} / {needle}");
        }
    }

    #[test]
    fn odd_capitals_hold_one_per_first_character() {
        let table = super::odd_capitals();
        assert!(table.windows(2).all(|pair| pair[0].0 != pair[1].0));
        assert!(table.contains(&('i', 'İ')) && table.contains(&('σ', 'ς')) && table.contains(&('k', '\u{212A}')));
    }

    #[test]
    fn items_moved_to_the_top_together_keep_their_order() {
        let db = Database::new(":memory:").unwrap();
        let ids: Vec<i64> = ["一", "二", "三", "四"].iter().map(|text| add(&db, text)).collect();
        // 列表从新到旧：四 三 二 一；把「一」和「三」挪上去，传入顺序不影响结果
        db.move_items_to_top(&[ids[0], ids[2], 999]).unwrap();
        let order: Vec<String> = db.query_items(0, 10, None, &FilterRule::default(), None, None, false)
            .unwrap().into_iter().map(|item| item.content).collect();
        assert_eq!(order, vec!["三", "一", "四", "二"]);
    }

    #[test]
    fn moving_an_ungrouped_item_is_an_error_not_a_panic() {
        let db = Database::new(":memory:").unwrap();
        let first = add(&db, "一");
        let second = add(&db, "二");
        assert!(db.move_item_between(second, None, Some(first)).is_err());
    }

    fn clear_keeping_pinned_and_grouped(vacuum: bool) {
        let dir = std::env::temp_dir().join(format!("pyclipboard_clear_unpinned_{}_{}", std::process::id(), vacuum));
        std::fs::create_dir_all(&dir).unwrap();
        {
            let db = Database::new(dir.join("clipboard.db").to_str().unwrap()).unwrap();
            let group = db.create_group("收藏", None, None, 0, None).unwrap();
            let image_file = |id: &str| db.get_images_dir().join(format!("{}.png", id));
            let with_image = |text: &str, image_id: &str| {
                let mut item = PyClipboardItem::new(0, text.to_string(), "image".to_string());
                item.image_id = Some(image_id.to_string());
                std::fs::write(image_file(image_id), b"png").unwrap();
                db.insert_item(&item).unwrap()
            };

            let plain = with_image("普通", "plain");
            let pinned = with_image("置顶", "pinned");
            let grouped = with_image("分组", "grouped");
            let both = with_image("置顶又分组", "both");
            db.toggle_pin(pinned).unwrap();
            db.toggle_pin(both).unwrap();
            db.move_items_to_group(&[grouped], Some(group), false).unwrap();
            db.move_items_to_group(&[both], Some(group), false).unwrap();

            db.clear_unpinned_ungrouped(vacuum).unwrap();

            assert!(db.get_item_by_id(plain).unwrap().is_none());
            for kept in [pinned, grouped, both] {
                assert!(db.get_item_by_id(kept).unwrap().is_some());
            }
            assert!(!image_file("plain").exists());
            for kept in ["pinned", "grouped", "both"] {
                assert!(image_file(kept).exists());
            }
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn clearing_unpinned_ungrouped_keeps_pinned_and_grouped_items() {
        clear_keeping_pinned_and_grouped(true);
        clear_keeping_pinned_and_grouped(false);
    }

    #[test]
    fn clearing_without_vacuum_deletes_rows_but_leaves_the_file_size() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_clear_novacuum_{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("clipboard.db");
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            let blob: Vec<u8> = (0..4_000_000u32).map(|i| (i.wrapping_mul(2_654_435_761) >> 24) as u8).collect();
            let id = add(&db, "大图");
            db.replace_formats(id, &[(8, "CF_DIB".to_string(), blob, false)]).unwrap();
            let _ = db.conn.execute_batch("PRAGMA wal_checkpoint(TRUNCATE);");

            db.clear_unpinned_ungrouped(false).unwrap();
            let _ = db.conn.execute_batch("PRAGMA wal_checkpoint(TRUNCATE);");
            assert!(db.get_item_by_id(id).unwrap().is_none());
            // 行已删，空间只是进了空闲页，库文件没缩
            assert!(std::fs::metadata(&path).unwrap().len() > 3_000_000);
            let free_pages: i64 = db.conn.query_row("PRAGMA freelist_count", [], |row| row.get(0)).unwrap();
            assert!(free_pages > 0);

            db.clear_unpinned_ungrouped(true).unwrap();
            assert!(std::fs::metadata(&path).unwrap().len() < 1_000_000);
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn clearing_history_gives_the_space_back_right_away() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_clear_{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("clipboard.db");
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            let blob: Vec<u8> = (0..4_000_000u32).map(|i| (i.wrapping_mul(2_654_435_761) >> 24) as u8).collect();
            let id = add(&db, "大图");
            db.replace_formats(id, &[(8, "CF_DIB".to_string(), blob, false)]).unwrap();
            let _ = db.conn.execute_batch("PRAGMA wal_checkpoint(TRUNCATE);");
            assert!(std::fs::metadata(&path).unwrap().len() > 3_000_000);

            db.clear_all(false).unwrap();
            assert!(std::fs::metadata(&path).unwrap().len() < 1_000_000);
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    fn group_contents(db: &Database, group_id: Option<i64>) -> Vec<String> {
        db.query_by_group(group_id, 0, 50).unwrap().into_iter().map(|item| item.content).collect()
    }

    #[test]
    fn query_by_group_covers_grouped_and_ungrouped_items() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let grouped = add(&db, "分组里的");
        db.move_items_to_group(&[grouped], Some(group), false).unwrap();
        add(&db, "没分组的");
        assert_eq!(group_contents(&db, Some(group)), vec!["分组里的"]);
        assert_eq!(group_contents(&db, None), vec!["没分组的"]);
    }

    #[test]
    fn a_group_is_searched_and_filtered_before_paging() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let other = db.create_group("其他", None, None, 0, None).unwrap();
        let in_group = |id: i64, group_id: i64| db.move_items_to_group(&[id], Some(group_id), false).unwrap();
        for index in 0..60 {
            in_group(add(&db, &format!("plain {index}")), group);
        }
        let ecole = add(&db, "École 50%");
        in_group(ecole, group);
        let mut titled = PyClipboardItem::new(0, "body".to_string(), "text".to_string());
        titled.title = Some("Ünïcode title".to_string());
        in_group(db.insert_item(&titled).unwrap(), group);
        in_group(db.insert_item(&PyClipboardItem::new(0, "[10x10]".to_string(), "image".to_string())).unwrap(), group);
        in_group(add(&db, "école elsewhere"), other);

        let page = |offset: i64, limit: i64, search: Option<&str>, kind: Option<&str>, range: Option<(i64, i64)>| -> Vec<String> {
            let filter = FilterRule { kind: kind.map(str::to_string), app: None };
            db.query_group_items(group, offset, limit, search.map(str::to_string), &filter, range.map(|r| r.0), range.map(|r| r.1))
                .unwrap().into_iter().map(|item| item.content).collect()
        };
        // 匹配项排在 60 条之后，第一页照样能找到；大小写不同的非英文字母也算匹配
        assert_eq!(page(0, 10, Some("écOLE"), None, None), vec!["École 50%"]);
        assert_eq!(page(0, 10, Some("ÜNÏCODE"), None, None), vec!["body"]);
        assert_eq!(page(0, 10, Some("50%"), None, None), vec!["École 50%"]);
        assert_eq!(page(0, 10, Some("   "), None, None).len(), 10);
        // 筛选后再分页：plain 1、plain 10…plain 19 共 11 条
        assert_eq!(page(0, 100, Some("plain 1"), None, None).len(), 11);
        assert_eq!(page(10, 5, Some("plain 1"), None, None), vec!["plain 19"]);
        assert_eq!(page(0, 100, None, Some("image"), None), vec!["[10x10]"]);
        assert_eq!(page(0, 100, None, Some("text"), None).len(), 62);

        db.conn.execute("UPDATE clipboard SET created_at = 1000 WHERE id = ?1", [ecole]).unwrap();
        assert_eq!(page(0, 100, None, None, Some((500, 2000))), vec!["École 50%"]);
        assert!(page(0, 100, Some("plain"), None, Some((500, 2000))).is_empty());
        assert!(db.query_group_items(group, 0, 10, None, &FilterRule::kind("email"), None, None).is_err());
    }

    #[test]
    fn history_can_leave_out_grouped_items() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let grouped = add(&db, "select * from");
        let pinned_grouped = add(&db, "置顶又分组");
        db.move_items_to_group(&[grouped], Some(group), false).unwrap();
        db.move_items_to_group(&[pinned_grouped], Some(group), false).unwrap();
        db.toggle_pin(pinned_grouped).unwrap();
        add(&db, "select 1");
        let history = |ungrouped_only: bool, search: Option<&str>| -> Vec<String> {
            db.query_items(0, 50, search.map(str::to_string), &FilterRule::default(), None, None, ungrouped_only)
                .unwrap().into_iter().map(|item| item.content).collect()
        };
        assert_eq!(history(false, None), vec!["置顶又分组", "select 1", "select * from"]);
        assert_eq!(history(true, None), vec!["select 1"]);
        assert_eq!(history(true, Some("select")), vec!["select 1"]);
        // 移出分组后回到历史，排在最前
        db.move_items_to_group(&[grouped], None, false).unwrap();
        assert_eq!(history(true, None), vec!["select * from", "select 1"]);
    }

    #[test]
    fn items_carry_their_group() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let grouped = add(&db, "分组里的");
        let loose = add(&db, "没分组的");
        db.move_items_to_group(&[grouped], Some(group), false).unwrap();
        assert_eq!(db.get_item_by_id(grouped).unwrap().unwrap().group_id, Some(group));
        assert_eq!(db.get_item_by_id(loose).unwrap().unwrap().group_id, None);
        // 再复制一次同样的内容，复用的仍是分组里那条
        assert_eq!(add(&db, "分组里的"), grouped);
        assert_eq!(db.get_item_by_id(grouped).unwrap().unwrap().group_id, Some(group));
    }

    fn add_file(db: &Database, path: &str) -> i64 {
        db.insert_item(&PyClipboardItem::new(0, path.to_string(), "file".to_string())).unwrap()
    }

    #[test]
    fn a_quick_launch_group_only_takes_files() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("启动", None, None, group_kind::FILE, None).unwrap();
        let text = add(&db, "文本");
        let file = add_file(&db, "C:/a.txt");
        assert!(db.move_items_to_group(&[text], Some(group), false).is_err());
        db.move_items_to_group(&[file], Some(group), false).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["C:/a.txt"]);
        // 被拒绝的条目原样留着
        assert_eq!(group_contents(&db, None), vec!["文本"]);
    }

    #[test]
    fn a_filter_group_takes_nothing() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("只看图片", None, None, group_kind::FILTER, Some(&FilterRule::kind("image"))).unwrap();
        assert!(db.move_items_to_group(&[add(&db, "文本")], Some(group), false).is_err());
        assert!(db.move_items_to_group(&[add_file(&db, "C:/a.txt")], Some(group), false).is_err());
        assert!(group_contents(&db, Some(group)).is_empty());
    }

    #[test]
    fn moving_into_a_missing_group_is_an_error_but_leaving_a_group_is_not() {
        let db = Database::new(":memory:").unwrap();
        let item = add(&db, "x");
        assert!(db.move_items_to_group(&[item], Some(999), false).is_err());
        let group = db.create_group("收藏", None, None, group_kind::NORMAL, None).unwrap();
        db.move_items_to_group(&[item], Some(group), false).unwrap();
        db.move_items_to_group(&[item], None, false).unwrap();
        assert_eq!(group_contents(&db, None), vec!["x"]);
    }

    #[test]
    fn a_group_with_content_cannot_become_a_filter_group() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, group_kind::NORMAL, None).unwrap();
        let item = add(&db, "x");
        db.move_items_to_group(&[item], Some(group), false).unwrap();
        assert!(db.update_group(group, "收藏", None, None, group_kind::FILTER, Some(&FilterRule::kind("text"))).is_err());
        let kept = db.get_groups().unwrap().into_iter().find(|g| g.id == group).unwrap();
        assert_eq!(kept.group_type, group_kind::NORMAL);

        // 腾空后可以改；筛选分组改回别的类型不受限制
        db.move_items_to_group(&[item], None, false).unwrap();
        db.update_group(group, "只看文本", None, None, group_kind::FILTER, Some(&FilterRule::kind("text"))).unwrap();
        db.update_group(group, "只看图片", None, None, group_kind::FILTER, Some(&FilterRule::kind("image"))).unwrap();
        db.update_group(group, "收藏", None, None, group_kind::FILE, None).unwrap();
    }

    #[test]
    fn a_group_with_text_can_still_become_quick_launch() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, group_kind::NORMAL, None).unwrap();
        db.move_items_to_group(&[add(&db, "x")], Some(group), false).unwrap();
        db.update_group(group, "收藏", None, None, group_kind::FILE, None).unwrap();
    }

    #[test]
    fn unknown_group_types_are_refused() {
        let db = Database::new(":memory:").unwrap();
        assert!(db.create_group("坏", None, None, 99, None).is_err());
        let group = db.create_group("好", None, None, group_kind::NORMAL, None).unwrap();
        assert!(db.update_group(group, "好", None, None, -1, None).is_err());
    }

    #[test]
    fn a_missing_neighbour_puts_the_item_at_the_edge_instead_of_overflowing() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let ids: Vec<i64> = ["一", "二", "三"].iter().map(|text| {
            let id = add(&db, text);
            db.move_items_to_group(&[id], Some(group), false).unwrap();
            id
        }).collect();
        db.reindex(OrderScope::GroupItems(group)).unwrap();
        db.delete_item(ids[2]).unwrap();

        // 下方邻居已被删：放到末尾
        db.move_item_between(ids[0], Some(ids[1]), Some(ids[2])).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["二", "一"]);
        // 上方邻居已被删：放到最前
        db.move_item_between(ids[0], Some(ids[2]), Some(ids[1])).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["一", "二"]);
    }

    fn history_contents(db: &Database) -> Vec<String> {
        db.query_items(0, 50, None, &FilterRule::default(), None, None, false)
            .unwrap().into_iter().map(|item| item.content).collect()
    }

    #[test]
    fn items_added_to_a_group_go_last_or_first_below_the_pinned() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let older = add(&db, "先复制的");
        let newer = add(&db, "后复制的");
        let pinned = add(&db, "置顶的");
        db.toggle_pin(pinned).unwrap();

        // 排在最后按加入的先后，不按复制的先后
        db.move_items_to_group(&[newer], Some(group), false).unwrap();
        db.move_items_to_group(&[older], Some(group), false).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["后复制的", "先复制的"]);
        // 置顶的总在上面，排在最前的紧挨着它
        db.move_items_to_group(&[pinned], Some(group), false).unwrap();
        let first = add(&db, "排在最前");
        db.move_items_to_group(&[first], Some(group), true).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["置顶的", "排在最前", "后复制的", "先复制的"]);

        // 已在这个分组里的不挪
        db.move_items_to_group(&[older], Some(group), true).unwrap();
        assert_eq!(group_contents(&db, Some(group)).last().map(String::as_str), Some("先复制的"));
        // 移出再加回来算新加入的
        db.move_items_to_group(&[older], None, false).unwrap();
        db.move_items_to_group(&[older], Some(group), true).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["置顶的", "先复制的", "排在最前", "后复制的"]);
    }

    #[test]
    fn several_items_join_a_group_as_one_block_in_the_given_order() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let kept = add(&db, "原有");
        db.move_items_to_group(&[kept], Some(group), false).unwrap();
        let ids: Vec<i64> = ["甲", "乙", "丙", "丁"].iter().map(|text| add(&db, text)).collect();

        // 传入的先后就是组里的先后，不管复制的先后；整块排在最前
        db.move_items_to_group(&[ids[2], ids[0]], Some(group), true).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["丙", "甲", "原有"]);
        // 整块排在最后；已在组里的那条不挪位置，也不进块
        db.move_items_to_group(&[ids[3], ids[0], ids[1]], Some(group), false).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["丙", "甲", "原有", "丁", "乙"]);
        // 同一条重复传入只算一次，不存在的跳过
        let fresh = add(&db, "戊");
        db.move_items_to_group(&[fresh, 999, fresh], Some(group), false).unwrap();
        assert_eq!(group_contents(&db, Some(group)).last().map(String::as_str), Some("戊"));
        assert_eq!(group_contents(&db, Some(group)).len(), 6);
    }

    #[test]
    fn a_block_with_one_refused_item_moves_nothing() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("启动", None, None, group_kind::FILE, None).unwrap();
        let first = add_file(&db, "C:/a.txt");
        let text = add(&db, "文本");
        let second = add_file(&db, "C:/b.txt");
        assert!(db.move_items_to_group(&[first, text, second], Some(group), false).is_err());
        assert!(group_contents(&db, Some(group)).is_empty());
        assert_eq!(db.get_item_by_id(first).unwrap().unwrap().group_id, None);
        assert!(db.move_items_to_group(&[first, second], Some(999), false).is_err());
        db.move_items_to_group(&[second, first], Some(group), false).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["C:/b.txt", "C:/a.txt"]);
    }

    #[test]
    fn several_items_leave_a_group_together() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let ids: Vec<i64> = ["甲", "乙", "丙"].iter().map(|text| add(&db, text)).collect();
        db.move_items_to_group(&ids, Some(group), false).unwrap();
        db.move_items_to_group(&[ids[0], ids[2]], None, false).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["乙"]);
        assert_eq!(group_contents(&db, None), vec!["甲", "丙"]);
    }

    #[test]
    fn items_that_leave_a_group_outlive_a_full_history() {
        for delete_the_group in [true, false] {
            let db = Database::new(":memory:").unwrap();
            let group = db.create_group("收藏", None, None, 0, None).unwrap();
            let kept: Vec<i64> = ["甲", "乙"].iter().map(|text| add(&db, text)).collect();
            db.move_items_to_group(&kept, Some(group), false).unwrap();
            for n in 0..5 {
                add(&db, &n.to_string());
            }
            if delete_the_group {
                db.delete_group(group, None, false).unwrap();
            } else {
                db.move_items_to_group(&kept, None, false).unwrap();
            }
            assert_eq!(history_contents(&db), vec!["乙", "甲", "4", "3", "2", "1", "0"]);
            add(&db, "新");
            db.cleanup_old_items(5).unwrap();
            assert_eq!(history_contents(&db), vec!["新", "乙", "甲", "4", "3"]);
        }
    }

    #[test]
    fn an_image_file_is_either_complete_or_absent() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_store_image_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let names = || {
            let mut names: Vec<String> = std::fs::read_dir(&dir).unwrap().map(|entry| entry.unwrap().file_name().into_string().unwrap()).collect();
            names.sort();
            names
        };
        assert!(store_image_file(&dir, "new", b"whole picture").unwrap());
        assert!(!store_image_file(&dir, "new", b"whole picture").unwrap());
        assert_eq!(std::fs::read(image_file(&dir, "new")).unwrap(), b"whole picture");
        // 早先写到一半的文件和留下的临时文件，再次复制同一张图时换成完整的
        std::fs::write(image_file(&dir, "cut"), b"whole").unwrap();
        std::fs::write(dir.join("cut.png.tmp"), b"who").unwrap();
        assert!(!store_image_file(&dir, "cut", b"whole picture").unwrap());
        assert_eq!(std::fs::read(image_file(&dir, "cut")).unwrap(), b"whole picture");
        assert_eq!(names(), ["cut.png", "new.png"]);
        // 换名失败时报错，不留临时文件
        std::fs::create_dir_all(image_file(&dir, "blocked").join("inside")).unwrap();
        assert!(store_image_file(&dir, "blocked", b"whole picture").is_err());
        assert_eq!(names(), ["blocked.png", "cut.png", "new.png"]);
        assert!(store_image_file(&dir.join("missing"), "new", b"whole picture").is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_full_disk_leaves_neither_a_record_nor_its_image() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_disk_full_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        {
            let db = Mutex::new(Database::new(&dir.join("clipboard.db").to_string_lossy()).unwrap());
            let images_dir = db.lock().get_images_dir();
            let store = |item: &PyClipboardItem, formats: &[(u32, String, Vec<u8>, bool)], png: &[u8]| store_capture_with_image(&db, &images_dir, item, formats, Some(png), 0);
            let picture = |image_id: &str| {
                let mut item = PyClipboardItem::new(0, format!("[{image_id}]"), "image".to_string());
                item.image_id = Some(image_id.to_string());
                item
            };
            let formats = |size: usize| vec![(8u32, "PNG".to_string(), vec![7u8; size], false)];
            let file = |image_id: &str| image_file(&images_dir, image_id);
            store(&picture("kept"), &formats(10), b"kept").unwrap();
            // 页数封顶后 SQLite 报的就是磁盘满
            let pages: i64 = db.lock().conn.query_row("PRAGMA page_count", [], |row| row.get(0)).unwrap();
            db.lock().conn.query_row(&format!("PRAGMA max_page_count = {}", pages + 2), [], |row| row.get::<_, i64>(0)).unwrap();
            let failure = store(&picture("lost"), &formats(1 << 20), b"lost").unwrap_err();
            assert!(failure.disk_full, "{}", failure.message);
            assert!(!file("lost").exists());
            // 别的记录在用的图片不删
            let mut same = picture("kept");
            same.content = "[again]".to_string();
            assert!(store(&same, &formats(1 << 20), b"kept").is_err());
            assert!(file("kept").exists());
            db.lock().conn.query_row("PRAGMA max_page_count = 1000000", [], |row| row.get::<_, i64>(0)).unwrap();
            store(&picture("lost"), &formats(1 << 20), b"lost").unwrap();
            assert!(file("lost").exists());
            // 图片文件写不成时记录照常入库
            std::fs::create_dir_all(file("blocked").join("inside")).unwrap();
            store(&picture("blocked"), &formats(10), b"blocked").unwrap();
            // 其他原因的失败
            db.lock().conn.execute_batch("CREATE TRIGGER refuse BEFORE INSERT ON clipboard BEGIN SELECT RAISE(ABORT, 'refused'); END").unwrap();
            let failure = store(&picture("refused"), &[], b"refused").unwrap_err();
            assert!(!failure.disk_full && failure.message.contains("refused"), "{}", failure.message);
            assert!(!file("refused").exists());
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_deleted_groups_items_can_go_to_another_group() {
        for at_top in [false, true] {
            let db = Database::new(":memory:").unwrap();
            let doomed = db.create_group("旧", None, None, 0, None).unwrap();
            let kept = db.create_group("新", None, None, 0, None).unwrap();
            let ids: Vec<i64> = ["一", "二", "三"].iter().map(|text| add(&db, text)).collect();
            db.move_items_to_group(&[ids[2], ids[0], ids[1]], Some(doomed), false).unwrap();
            db.move_items_to_group(&[add(&db, "原有")], Some(kept), false).unwrap();
            db.delete_group(doomed, Some(kept), at_top).unwrap();
            let expected = if at_top { ["三", "一", "二", "原有"] } else { ["原有", "三", "一", "二"] };
            assert_eq!(group_contents(&db, Some(kept)), expected);
            assert!(group_contents(&db, None).is_empty());
            assert_eq!(db.get_groups().unwrap().len(), 1);
        }
    }

    #[test]
    fn a_group_stays_when_the_other_cannot_take_all_of_it() {
        let db = Database::new(":memory:").unwrap();
        let doomed = db.create_group("旧", None, None, 0, None).unwrap();
        let files = db.create_group("快速启动", None, None, group_kind::FILE, None).unwrap();
        let filter = db.create_group("图片", None, None, group_kind::FILTER, Some(&FilterRule { kind: Some("image".to_string()), app: None })).unwrap();
        let plain = db.create_group("普通", None, None, 0, None).unwrap();
        db.move_items_to_group(&[add_file(&db, "C:/a.txt")], Some(doomed), false).unwrap();
        assert_eq!(db.group_contents(doomed).unwrap(), (1, vec![files, plain]));
        db.move_items_to_group(&[add(&db, "文本")], Some(doomed), false).unwrap();
        assert_eq!(db.group_contents(doomed).unwrap(), (2, vec![plain]));
        for target in [files, filter, doomed, 999] {
            assert!(db.delete_group(doomed, Some(target), false).is_err());
        }
        assert_eq!(db.get_groups().unwrap().len(), 4);
        assert_eq!(db.group_contents(doomed).unwrap().0, 2);
    }

    #[test]
    fn the_history_order_and_a_group_order_do_not_move_each_other() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("收藏", None, None, 0, None).unwrap();
        let a = add(&db, "a");
        let b = add(&db, "b");
        db.move_items_to_group(&[a], Some(group), false).unwrap();
        db.move_items_to_group(&[b], Some(group), false).unwrap();

        // 历史里移到最前、再复制一次，分组里的位置不变
        db.move_item_to_top(a).unwrap();
        assert_eq!(history_contents(&db), vec!["a", "b"]);
        add(&db, "b");
        assert_eq!(history_contents(&db), vec!["b", "a"]);
        assert_eq!(group_contents(&db, Some(group)), vec!["a", "b"]);

        // 分组里拖动，历史的顺序不变
        db.move_item_between(b, None, Some(a)).unwrap();
        assert_eq!(group_contents(&db, Some(group)), vec!["b", "a"]);
        assert_eq!(history_contents(&db), vec!["b", "a"]);
    }

    #[test]
    fn groups_are_renumbered_when_there_is_no_room_between_neighbours() {
        let db = Database::new(":memory:").unwrap();
        let ids: Vec<i64> = ["甲", "乙", "丙"].iter().map(|name| db.create_group(name, None, None, 0, None).unwrap()).collect();
        for (offset, id) in ids.iter().enumerate() {
            db.conn.execute("UPDATE groups SET item_order = ? WHERE id = ?", rusqlite::params![1000 + offset as i64, id]).unwrap();
        }
        db.move_group_between(ids[2], Some(ids[0]), Some(ids[1])).unwrap();
        let names: Vec<String> = db.get_groups().unwrap().into_iter().map(|group| group.name).collect();
        assert_eq!(names, vec!["甲", "丙", "乙"]);
        // 上下颠倒的邻居重新编号也放不下，报错而不是乱放
        assert!(db.move_group_between(ids[0], Some(ids[1]), Some(ids[2])).is_err());
    }

    fn text_formats(text: &str) -> Vec<(u32, String, Vec<u8>, bool)> {
        vec![(13, "CF_UNICODETEXT".to_string(), text.as_bytes().to_vec(), false)]
    }

    fn count(db: &Database) -> i64 {
        db.conn.query_row("SELECT COUNT(*) FROM clipboard", [], |row| row.get(0)).unwrap()
    }

    fn journal_dir(name: &str) -> std::path::PathBuf {
        let dir = std::env::temp_dir().join(format!("pyclipboard_{}_{}", name, std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn new_databases_use_wal_and_existing_ones_keep_their_mode() {
        let dir = journal_dir("journal_keep");
        let path = dir.join("clipboard.db");
        let open = || Database::new(path.to_str().unwrap()).unwrap();
        assert!(!open().single_file());
        {
            let db = open();
            db.set_single_file(true).unwrap();
            assert!(db.single_file());
            db.store_capture(&PyClipboardItem::new(0, "单文件".to_string(), "text".to_string()), &text_formats("单文件"), 0).unwrap();
            assert!(!dir.join("clipboard.db-wal").exists());
            assert!(!dir.join("clipboard.db-shm").exists());
        }
        {
            let db = open();
            assert!(db.single_file());
            assert_eq!(search(&db, "单文件"), vec!["单文件"]);
            db.set_single_file(false).unwrap();
        }
        assert!(!open().single_file());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn switching_fails_and_keeps_the_mode_while_another_connection_has_the_database() {
        let dir = journal_dir("journal_busy");
        let path = dir.join("clipboard.db");
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            let other = rusqlite::Connection::open(&path).unwrap();
            other.query_row("SELECT COUNT(*) FROM clipboard", [], |row| row.get::<_, i64>(0)).unwrap();
            assert!(db.set_single_file(true).is_err());
            assert!(!db.single_file());
            drop(other);
            db.set_single_file(true).unwrap();
            assert!(db.single_file());
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    // 复制一份「连接还开着」的库：-wal 里有还没写回库文件的记录，和进程异常结束后留下的一样
    fn copy_of_open_wal_database(name: &str, text: &str) -> std::path::PathBuf {
        let dir = journal_dir(name);
        let original = journal_dir(&format!("{name}_original"));
        let db = Database::new(original.join("clipboard.db").to_str().unwrap()).unwrap();
        db.store_capture(&PyClipboardItem::new(0, text.to_string(), "text".to_string()), &text_formats(text), 0).unwrap();
        for file in ["clipboard.db", "clipboard.db-wal"] {
            std::fs::copy(original.join(file), dir.join(file)).unwrap();
        }
        drop(db);
        let _ = std::fs::remove_dir_all(&original);
        dir
    }

    // 用文件夹占住 -shm 只在 Windows 上表现为文件访问错误
    #[test]
    #[cfg_attr(not(windows), ignore)]
    fn an_unusable_shm_file_falls_back_to_a_single_file_database_keeping_every_record() {
        let dir = copy_of_open_wal_database("shm_blocked", "没合并的记录");
        // -shm 的位置被一个文件夹占了：WAL 要的共享内存文件建不起来
        std::fs::create_dir(dir.join("clipboard.db-shm")).unwrap();
        let path = dir.join("clipboard.db");
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            assert!(db.single_file());
            assert_eq!(search(&db, "没合并的记录"), vec!["没合并的记录"]);
            assert!(!dir.join("clipboard.db-wal").exists());
            // 写入照常，且独占锁已放掉：别的连接能读
            db.store_capture(&PyClipboardItem::new(0, "之后的记录".to_string(), "text".to_string()), &text_formats("之后的记录"), 0).unwrap();
            let other = rusqlite::Connection::open(&path).unwrap();
            assert_eq!(other.query_row("SELECT COUNT(*) FROM clipboard", [], |row| row.get::<_, i64>(0)).unwrap(), 2);
        }
        // 转成单文件是写进库文件的，之后即使共享内存恢复正常也保持单文件
        std::fs::remove_dir(dir.join("clipboard.db-shm")).unwrap();
        let db = Database::new(path.to_str().unwrap()).unwrap();
        assert!(db.single_file());
        assert_eq!(count(&db), 2);
        drop(db);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_database_that_is_not_a_database_still_fails_to_open_after_the_fallback() {
        let dir = journal_dir("not_a_database");
        let path = dir.join("clipboard.db");
        std::fs::write(&path, vec![b'x'; 4096]).unwrap();
        let error = Database::new(path.to_str().unwrap()).err().unwrap();
        assert!(error.starts_with("打开数据库失败"), "{error}");
        assert_eq!(std::fs::read(&path).unwrap(), vec![b'x'; 4096]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_capture_whose_formats_fail_is_not_kept() {
        let db = Database::new(":memory:").unwrap();
        db.conn.execute_batch(
            "CREATE TRIGGER no_formats BEFORE INSERT ON clipboard_formats BEGIN SELECT RAISE(ABORT, 'x'); END;"
        ).unwrap();
        let item = PyClipboardItem::new(0, "会回滚".to_string(), "text".to_string());
        assert!(db.store_capture(&item, &text_formats("会回滚"), 0).is_err());
        assert_eq!(count(&db), 0);
    }

    #[test]
    fn a_failed_cleanup_still_keeps_the_capture_and_its_images() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_capture_cleanup_{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        {
            let db = Database::new(dir.join("clipboard.db").to_str().unwrap()).unwrap();
            let image_file = |id: &str| db.get_images_dir().join(format!("{}.png", id));
            let mut old = PyClipboardItem::new(0, "旧图".to_string(), "image".to_string());
            old.image_id = Some("old".to_string());
            std::fs::write(image_file("old"), b"png").unwrap();
            db.store_capture(&old, &[], 1).unwrap();

            db.conn.execute_batch(
                "CREATE TRIGGER no_delete BEFORE DELETE ON clipboard BEGIN SELECT RAISE(ABORT, 'x'); END;"
            ).unwrap();
            let id = db.store_capture(&PyClipboardItem::new(0, "新的".to_string(), "text".to_string()), &text_formats("新的"), 1).unwrap();
            assert_eq!(count(&db), 2);
            assert_eq!(db.get_formats(id).unwrap().len(), 1);
            assert!(image_file("old").exists());

            db.conn.execute_batch("DROP TRIGGER no_delete;").unwrap();
            db.store_capture(&PyClipboardItem::new(0, "再一条".to_string(), "text".to_string()), &[], 1).unwrap();
            assert_eq!(count(&db), 1);
            assert!(!image_file("old").exists());
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn old_databases_get_the_newer_columns() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_migrate_{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("clipboard.db");
        {
            let old = rusqlite::Connection::open(&path).unwrap();
            old.execute_batch(
                "CREATE TABLE clipboard (id INTEGER PRIMARY KEY AUTOINCREMENT, content TEXT NOT NULL,
                     html_content TEXT, content_type TEXT NOT NULL DEFAULT 'text', image_id TEXT, thumbnail TEXT,
                     item_order INTEGER NOT NULL DEFAULT 0, is_pinned INTEGER NOT NULL DEFAULT 0,
                     paste_count INTEGER NOT NULL DEFAULT 0, source_app TEXT, char_count INTEGER, group_id INTEGER,
                     created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL);
                 CREATE TABLE clipboard_formats (id INTEGER PRIMARY KEY AUTOINCREMENT, event_id INTEGER NOT NULL,
                     format_id INTEGER NOT NULL, format_name TEXT NOT NULL, data BLOB);
                 CREATE TABLE groups (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE, color TEXT,
                     icon TEXT, item_order INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL);
                 INSERT INTO clipboard (content, created_at, updated_at) VALUES ('旧内容', 1, 1);"
            ).unwrap();
        }
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            let id = db.create_group("新分组", None, None, 1, None).unwrap();
            assert_eq!(db.get_groups().unwrap().into_iter().find(|g| g.id == id).unwrap().group_type, 1);
            assert_eq!(search(&db, "旧内容"), vec!["旧内容"]);
            db.update_item(1, Some("标题"), "旧内容").unwrap();
            assert_eq!(db.get_item_by_id(1).unwrap().unwrap().title.as_deref(), Some("标题"));
            db.insert_formats(1, &[(13, "CF_UNICODETEXT".to_string(), vec![1, 2])]).unwrap();
            assert_eq!(db.get_formats(1).unwrap().len(), 1);
        }
        // 再开一次：列都在了，不再改表
        assert!(Database::new(path.to_str().unwrap()).is_ok());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn grouped_items_keep_their_order_when_the_group_order_is_added() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_group_order_{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("clipboard.db");
        {
            let old = rusqlite::Connection::open(&path).unwrap();
            old.execute_batch(
                "CREATE TABLE clipboard (id INTEGER PRIMARY KEY AUTOINCREMENT, content TEXT NOT NULL,
                     html_content TEXT, content_type TEXT NOT NULL DEFAULT 'text', image_id TEXT, thumbnail TEXT,
                     item_order INTEGER NOT NULL DEFAULT 0, is_pinned INTEGER NOT NULL DEFAULT 0,
                     paste_count INTEGER NOT NULL DEFAULT 0, source_app TEXT, char_count INTEGER, group_id INTEGER,
                     created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL);
                 CREATE TABLE groups (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE, color TEXT,
                     icon TEXT, item_order INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL);
                 INSERT INTO groups (id, name, item_order, created_at) VALUES (1, '收藏', 1000, 1);
                 INSERT INTO clipboard (content, item_order, group_id, created_at, updated_at) VALUES
                     ('三', 3000, 1, 1, 1), ('一', 1000, 1, 1, 1), ('二', 2000, 1, 1, 1), ('没分组', 4000, NULL, 1, 1);"
            ).unwrap();
        }
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            assert_eq!(group_contents(&db, Some(1)), vec!["一", "二", "三"]);
            db.move_items_to_group(&[add(&db, "最后")], Some(1), false).unwrap();
            db.move_items_to_group(&[add(&db, "最前")], Some(1), true).unwrap();
            assert_eq!(group_contents(&db, Some(1)), vec!["最前", "一", "二", "三", "最后"]);
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn corrupt_compressed_formats_are_an_error_and_null_data_reads_as_empty() {
        let db = Database::new(":memory:").unwrap();
        let id = add(&db, "x");
        db.conn.execute(
            "INSERT INTO clipboard_formats (event_id, format_id, format_name, data, compressed) VALUES (?1, 13, 'CF_UNICODETEXT', NULL, 0)",
            rusqlite::params![id],
        ).unwrap();
        assert_eq!(db.get_formats(id).unwrap(), vec![(13, "CF_UNICODETEXT".to_string(), Vec::new())]);

        db.conn.execute(
            "INSERT INTO clipboard_formats (event_id, format_id, format_name, data, compressed) VALUES (?1, 8, 'CF_DIB', X'0102030405', 1)",
            rusqlite::params![id],
        ).unwrap();
        assert!(db.get_formats(id).is_err());
    }

    #[test]
    fn large_formats_are_compressed_and_read_back_intact() {
        let db = Database::new(":memory:").unwrap();
        let id = add(&db, "大块");
        let data: Vec<u8> = (0..300_000u32).map(|i| (i % 7) as u8).collect();
        db.insert_formats(id, &[(8, "CF_DIB".to_string(), data.clone())]).unwrap();
        let stored: (i64, i64) = db.conn.query_row(
            "SELECT compressed, length(data) FROM clipboard_formats WHERE event_id = ?", rusqlite::params![id],
            |row| Ok((row.get(0)?, row.get(1)?)),
        ).unwrap();
        assert_eq!(stored.0, 1);
        assert!((stored.1 as usize) < data.len());
        assert_eq!(db.get_formats(id).unwrap()[0].2, data);
    }

    #[test]
    fn paste_count_goes_up_and_a_missing_item_counts_zero() {
        let db = Database::new(":memory:").unwrap();
        let id = add(&db, "x");
        assert_eq!(db.increment_paste_count(id).unwrap(), 1);
        assert_eq!(db.increment_paste_count(id).unwrap(), 2);
        assert_eq!(db.get_item_by_id(id).unwrap().unwrap().paste_count, 2);
        assert_eq!(db.increment_paste_count(id + 100).unwrap(), 0);
    }

    #[test]
    fn copies_are_merged_only_when_text_and_html_both_match() {
        let db = Database::new(":memory:").unwrap();
        let plain = add(&db, "同一句");
        assert_eq!(add(&db, "同一句"), plain);
        let mut rich = PyClipboardItem::new(0, "同一句".to_string(), "text".to_string());
        rich.html_content = Some("<b>同一句</b>".to_string());
        let rich_id = db.insert_item(&rich).unwrap();
        assert_ne!(rich_id, plain);
        assert_eq!(db.insert_item(&rich).unwrap(), rich_id);
        // 合并后排到最前
        let first = db.query_items(0, 1, None, &FilterRule::default(), None, None, false).unwrap()[0].id;
        assert_eq!(first, rich_id);
    }
}

#[cfg(test)]
mod sub_kind_tests {
    use super::Database;
    use crate::file_kind;
    use crate::group_kind::{self, FilterRule};
    use crate::text_kind;
    use crate::types::PyClipboardItem;

    fn add_from(db: &Database, text: &str, app: Option<&str>) -> i64 {
        let mut item = PyClipboardItem::new(0, text.to_string(), "text".to_string());
        item.source_app = app.map(str::to_string);
        db.insert_item(&item).unwrap()
    }

    fn sub_kind(db: &Database, id: i64) -> String {
        db.get_item_by_id(id).unwrap().unwrap().sub_kind
    }

    fn matching(db: &Database, rule: FilterRule) -> Vec<String> {
        let mut found: Vec<String> = db.query_items(0, 50, None, &rule, None, None, false)
            .unwrap().into_iter().map(|item| item.content).collect();
        found.sort();
        found
    }

    #[test]
    fn new_items_get_their_sub_kind() {
        let db = Database::new(":memory:").unwrap();
        assert_eq!(sub_kind(&db, add_from(&db, "https://example.com", None)), text_kind::URL);
        assert_eq!(sub_kind(&db, add_from(&db, r"C:\a.txt", None)), text_kind::PATH);
        assert_eq!(sub_kind(&db, add_from(&db, "一句话", None)), text_kind::PLAIN);
        let image = db.insert_item(&PyClipboardItem::new(0, "[1x1]".to_string(), "image".to_string())).unwrap();
        assert_eq!(sub_kind(&db, image), text_kind::PLAIN);
        // 带取色标记的由监听线程判好传进来
        let mut marked = PyClipboardItem::new(0, "255, 0, 0".to_string(), "text".to_string());
        marked.sub_kind = text_kind::COLOR.to_string();
        assert_eq!(sub_kind(&db, db.insert_item(&marked).unwrap()), text_kind::COLOR);
    }

    #[test]
    fn a_repeated_copy_takes_the_new_source_and_sub_kind() {
        let db = Database::new(":memory:").unwrap();
        let id = add_from(&db, "255, 0, 0", Some("Code.exe"));
        assert_eq!(sub_kind(&db, id), text_kind::PLAIN);
        let mut marked = PyClipboardItem::new(0, "255, 0, 0".to_string(), "text".to_string());
        marked.sub_kind = text_kind::COLOR.to_string();
        marked.source_app = Some("jietuba_lite.exe".to_string());
        assert_eq!(db.insert_item(&marked).unwrap(), id);
        let item = db.get_item_by_id(id).unwrap().unwrap();
        assert_eq!((item.sub_kind.as_str(), item.source_app.as_deref()), (text_kind::COLOR, Some("jietuba_lite.exe")));
        // 这次拿不到来源：保留上次的
        assert_eq!(add_from(&db, "255, 0, 0", None), id);
        assert_eq!(db.get_item_by_id(id).unwrap().unwrap().source_app.as_deref(), Some("jietuba_lite.exe"));
    }

    fn add_files(db: &Database, paths: &[&str]) -> i64 {
        let content = serde_json::json!({ "files": paths }).to_string();
        db.insert_item(&PyClipboardItem::new(0, content, "file".to_string())).unwrap()
    }

    #[test]
    fn new_file_items_get_their_file_kind() {
        let db = Database::new(":memory:").unwrap();
        assert_eq!(sub_kind(&db, add_files(&db, &[r"C:\报价单.xlsm"])), "spreadsheet");
        assert_eq!(sub_kind(&db, add_files(&db, &[r"C:\a.md", r"D:\b.markdown"])), "markdown");
        assert_eq!(sub_kind(&db, add_files(&db, &[r"C:\资料"])), file_kind::FOLDER);
        assert_eq!(sub_kind(&db, add_files(&db, &[r"C:\a.png", r"C:\b.pdf"])), "");
        assert_eq!(sub_kind(&db, add_files(&db, &[r"C:\model.3mf"])), "");
    }

    #[test]
    fn editing_a_file_item_redetects_it() {
        let db = Database::new(":memory:").unwrap();
        let id = add_files(&db, &[r"C:\a.png"]);
        let content = serde_json::json!({ "files": [r"C:\a.docx"] }).to_string();
        db.update_item(id, None, &content).unwrap();
        assert_eq!(sub_kind(&db, id), "document");
        // 文本按文字判，不会被当成文件路径列表
        let text = add_from(&db, "一句话", None);
        db.update_item(text, None, &content).unwrap();
        assert_eq!(sub_kind(&db, text), text_kind::PLAIN);
    }

    #[test]
    fn history_filters_by_file_kind() {
        let db = Database::new(":memory:").unwrap();
        add_files(&db, &[r"C:\a.xlsx"]);
        add_files(&db, &[r"C:\b.pdf"]);
        add_files(&db, &[r"C:\资料"]);
        add_from(&db, r"C:\c.xlsx", None);
        let files = |kind: &str| matching(&db, FilterRule::kind(kind)).len();
        assert_eq!(files("file:spreadsheet"), 1);
        assert_eq!(files("file:pdf"), 1);
        assert_eq!(files("file:folder"), 1);
        assert_eq!(files("file"), 3);
        assert_eq!(files("path"), 1);
    }

    #[test]
    fn editing_the_text_redetects_it() {
        let db = Database::new(":memory:").unwrap();
        let id = add_from(&db, "一句话", None);
        db.update_item(id, None, "www.example.com").unwrap();
        assert_eq!(sub_kind(&db, id), text_kind::URL);
        db.update_item(id, Some("标题"), "www.example.com").unwrap();
        assert_eq!(sub_kind(&db, id), text_kind::URL);
    }

    #[test]
    fn history_filters_by_kind_and_source() {
        let db = Database::new(":memory:").unwrap();
        add_from(&db, "https://a.com", Some("chrome.exe"));
        add_from(&db, "#fff", Some("Code.exe"));
        add_from(&db, r"C:\a.txt", Some("explorer.exe"));
        add_from(&db, "普通", Some("CHROME.EXE"));
        add_from(&db, "截图吧取的", Some("jietuba_pp.exe"));
        add_from(&db, "开发版取的", Some("jietuba_cpp.exe"));
        add_from(&db, "不知道来源", None);
        let rule = |kind: Option<&str>, app: Option<&str>| FilterRule { kind: kind.map(str::to_string), app: app.map(str::to_string) };

        assert_eq!(matching(&db, FilterRule::kind("url")), vec!["https://a.com"]);
        assert_eq!(matching(&db, FilterRule::kind("color")), vec!["#fff"]);
        assert_eq!(matching(&db, FilterRule::kind("path")), vec![r"C:\a.txt"]);
        assert_eq!(matching(&db, FilterRule::kind("text")).len(), 7);
        assert!(matching(&db, FilterRule::kind("image")).is_empty());
        assert_eq!(matching(&db, rule(None, Some("Chrome.exe"))), vec!["https://a.com", "普通"]);
        assert_eq!(matching(&db, rule(Some("url"), Some("chrome.exe"))), vec!["https://a.com"]);
        assert_eq!(matching(&db, rule(None, Some(group_kind::OWN_APP))), vec!["开发版取的", "截图吧取的"]);
        assert!(db.query_items(0, 50, None, &FilterRule::kind("email"), None, None, false).is_err());
    }

    #[test]
    fn kind_pages_walk_an_index_in_display_order() {
        let db = Database::new(":memory:").unwrap();
        let own = FilterRule { kind: Some("image".to_string()), app: Some(group_kind::OWN_APP.to_string()) };
        for rule in [FilterRule::kind("image"), FilterRule::kind("text"), FilterRule::kind("url"), FilterRule::kind("file:pdf"), own] {
            let (conditions, params) = rule.sql_conditions();
            let sql = format!("EXPLAIN QUERY PLAN SELECT {} FROM clipboard WHERE {} {} LIMIT 38", super::ITEM_COLUMNS, conditions.join(" AND "), super::HISTORY_ORDER);
            let mut stmt = db.conn.prepare(&sql).unwrap();
            let plan: Vec<String> = stmt.query_map(rusqlite::params_from_iter(params.iter()), |row| row.get(3))
                .unwrap().collect::<Result<_, _>>().unwrap();
            assert!(plan.iter().any(|step| step.starts_with("SEARCH clipboard USING INDEX idx_clipboard_")), "{rule:?}: {plan:?}");
            assert!(!plan.iter().any(|step| step.contains("TEMP B-TREE")), "{rule:?}: {plan:?}");
        }
    }

    #[test]
    fn source_apps_are_counted_with_own_builds_merged() {
        let db = Database::new(":memory:").unwrap();
        for (text, app) in [("1", "chrome.exe"), ("2", "Chrome.exe"), ("3", "jietuba_lite.exe"), ("4", "jietuba_pp.exe"),
                            ("5", "jietuba_cpp.exe"), ("6", "Code.exe"), ("7", "")] {
            add_from(&db, text, Some(app));
        }
        add_from(&db, "8", None);
        let apps = db.source_apps().unwrap();
        assert_eq!(apps[0], (group_kind::OWN_APP.to_string(), 3));
        assert_eq!(apps[1].1, 2);
        assert!(apps[1].0.eq_ignore_ascii_case("chrome.exe"));
        assert_eq!(apps[2], ("Code.exe".to_string(), 1));
        assert_eq!(apps.len(), 3);
    }

    #[test]
    fn quick_launch_takes_paths_and_links_but_not_plain_text() {
        let db = Database::new(":memory:").unwrap();
        let group = db.create_group("启动", None, None, group_kind::FILE, None).unwrap();
        assert!(db.move_items_to_group(&[add_from(&db, "一句话", None)], Some(group), false).is_err());
        db.move_items_to_group(&[add_from(&db, r#""D:\工具\a.exe""#, None)], Some(group), false).unwrap();
        for link in ["https://example.com/page", "www.example.com", "ftp://example.com/file"] {
            db.move_items_to_group(&[add_from(&db, link, None)], Some(group), false).unwrap();
        }
        assert!(db.move_items_to_group(&[add_from(&db, "#aabbcc", None)], Some(group), false).is_err());
    }

    #[test]
    fn filter_groups_need_a_rule_and_other_groups_keep_none() {
        let db = Database::new(":memory:").unwrap();
        assert!(db.create_group("缺规则", None, None, group_kind::FILTER, None).is_err());
        assert!(db.create_group("空规则", None, None, group_kind::FILTER, Some(&FilterRule::default())).is_err());
        let rule = FilterRule { kind: Some("image".to_string()), app: Some("Weixin.exe".to_string()) };
        let filter = db.create_group("微信图片", None, None, group_kind::FILTER, Some(&rule)).unwrap();
        let normal = db.create_group("收藏", None, None, group_kind::NORMAL, Some(&rule)).unwrap();
        let groups = db.get_groups().unwrap();
        let find = |id: i64| groups.iter().find(|group| group.id == id).unwrap().clone();
        assert_eq!(find(filter).filter_rule, Some(rule));
        assert_eq!(find(normal).filter_rule, None);

        // 改回普通分组时规则清掉
        db.update_group(filter, "微信图片", None, None, group_kind::NORMAL, None).unwrap();
        let stored: Option<String> = db.conn
            .query_row("SELECT filter_rule FROM groups WHERE id = ?", [filter], |row| row.get(0)).unwrap();
        assert_eq!(stored, None);
    }

    #[test]
    fn old_rows_and_filter_groups_are_upgraded_once() {
        let dir = std::env::temp_dir().join(format!("pyclipboard_sub_kind_{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("clipboard.db");
        let _ = std::fs::remove_file(&path);
        {
            // 加 sub_kind / filter_rule 之前的库，模拟旧版本写进来的内容和开发库里的筛选分组
            let old = rusqlite::Connection::open(&path).unwrap();
            old.execute_batch(
                "CREATE TABLE clipboard (id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT, content TEXT NOT NULL,
                     html_content TEXT, content_type TEXT NOT NULL DEFAULT 'text', image_id TEXT, thumbnail TEXT,
                     item_order INTEGER NOT NULL DEFAULT 0, is_pinned INTEGER NOT NULL DEFAULT 0,
                     paste_count INTEGER NOT NULL DEFAULT 0, source_app TEXT, char_count INTEGER, group_id INTEGER,
                     created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL);
                 CREATE TABLE clipboard_formats (id INTEGER PRIMARY KEY AUTOINCREMENT, event_id INTEGER NOT NULL,
                     format_id INTEGER NOT NULL, format_name TEXT NOT NULL, data BLOB, compressed INTEGER NOT NULL DEFAULT 0);
                 CREATE TABLE groups (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE, color TEXT,
                     icon TEXT, item_order INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL,
                     group_type INTEGER NOT NULL DEFAULT 0);
                 INSERT INTO clipboard (id, content, content_type, created_at, updated_at) VALUES
                     (1, 'https://a.com', 'text', 1, 1), (2, '12, 34, 56', 'text', 1, 1),
                     (3, '[1x1]', 'image', 1, 1), (4, '普通', 'text', 1, 1),
                     (5, '{\"files\": [\"C:\\\\a.pptx\"]}', 'file', 1, 1), (6, '{\"files\": [\"C:\\\\资料\"]}', 'file', 1, 1);
                 INSERT INTO clipboard_formats (event_id, format_id, format_name, data) VALUES (2, 49999, 'Jietuba.Color', X'31');
                 INSERT INTO groups (name, created_at, item_order, group_type) VALUES
                     ('文字', 1, 1, 3), ('图片', 1, 2, 4), ('文件', 1, 3, 5), ('收藏', 1, 4, 0);"
            ).unwrap();
        }
        let kinds = |db: &Database| -> Vec<String> { (1..=6).map(|id| sub_kind(db, id)).collect() };
        let expected = vec!["url", "color", "", "", "presentation", file_kind::FOLDER];
        let rules = |db: &Database| -> Vec<(i64, Option<FilterRule>)> {
            db.get_groups().unwrap().into_iter().map(|group| (group.group_type, group.filter_rule)).collect()
        };
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            assert_eq!(kinds(&db), expected);
            assert_eq!(rules(&db), vec![
                (group_kind::FILTER, Some(FilterRule::kind("text"))),
                (group_kind::FILTER, Some(FilterRule::kind("image"))),
                (group_kind::FILTER, Some(FilterRule::kind("file"))),
                (group_kind::NORMAL, None),
            ]);
            // 旧版本又写进来没判过的文本和文件
            db.conn.execute("INSERT INTO clipboard (content, created_at, updated_at) VALUES ('#abc', 1, 1)", []).unwrap();
            db.conn.execute(
                "INSERT INTO clipboard (content, content_type, created_at, updated_at) VALUES (?, 'file', 1, 1)",
                [serde_json::json!({ "files": [r"C:\a.pdf"] }).to_string()],
            ).unwrap();
        }
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            assert_eq!(sub_kind(&db, 7), text_kind::COLOR);
            assert_eq!(sub_kind(&db, 8), "pdf");
            assert_eq!(kinds(&db), expected);
            // 规则版本落后时全部文本和文件重判，取色标记仍从原始格式里认出；图片不动
            db.conn.execute("UPDATE clipboard SET sub_kind = 'path' WHERE id IN (1, 2)", []).unwrap();
            db.conn.execute("UPDATE clipboard SET sub_kind = 'video' WHERE id IN (5, 6)", []).unwrap();
            db.conn.execute_batch("PRAGMA user_version = 1").unwrap();
        }
        {
            let db = Database::new(path.to_str().unwrap()).unwrap();
            assert_eq!(kinds(&db), expected);
        }
        let _ = std::fs::remove_dir_all(&dir);
    }
}
