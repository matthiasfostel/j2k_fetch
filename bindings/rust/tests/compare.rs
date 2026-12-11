//! Compares the crate's output with the native j2k_fetch tool's, for files,
//! memory, a custom reader and HTTP (tests/range_server.py), and checks
//! concurrent fetches and errors.
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};

use j2k_fetch::{fetch, fetch_file, fetch_memory, fetch_url, fetch_with, Format, Options, RangeRead};

fn root() -> PathBuf {
    PathBuf::from(env!("J2K_FETCH_REPO_ROOT"))
}

fn data(name: &str) -> PathBuf {
    root().join("tests").join("data").join(name)
}

fn native(name: &str, discard: u32, format: Format) -> Vec<u8> {
    let tool = Path::new(env!("J2K_FETCH_NATIVE_TOOL"));
    let dir = std::env::temp_dir().join(format!("j2kf-rust-{}-{:?}", std::process::id(), std::thread::current().id()));
    std::fs::create_dir_all(&dir).unwrap();
    let out = dir.join(if format == Format::Jph { "out.jph" } else { "out.j2c" });
    let mut cmd = Command::new(tool);
    cmd.arg(data(name)).args(["-d", &discard.to_string(), "-o"]).arg(&out);
    cmd.args(["--whole-below", "0", "--fixed"]);
    if format == Format::Part1 {
        cmd.arg("--part1");
    }
    let run = cmd.output().expect("run the native j2k_fetch");
    assert!(run.status.success(), "{}", String::from_utf8_lossy(&run.stderr));
    std::fs::read(out).unwrap()
}

fn fixed(discard: u32, format: Format) -> Options {
    Options { format, whole_file_below: 0, adaptive: false, ..Options::discard(discard) }
}

struct Server {
    child: Child,
    base: String,
}

impl Server {
    fn start() -> Server {
        let mut child = Command::new("python3")
            .arg(root().join("tests").join("range_server.py"))
            .arg(root().join("tests").join("data"))
            .arg("0")
            .stdout(Stdio::piped())
            .spawn()
            .expect("start range_server.py");
        let mut line = String::new();
        BufReader::new(child.stdout.as_mut().unwrap()).read_line(&mut line).unwrap();
        let port = line.split("127.0.0.1:").nth(1).and_then(|s| s.split('/').next()).expect("server port");
        Server { child, base: format!("http://127.0.0.1:{}", port) }
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

struct VecReader {
    bytes: Vec<u8>,
    calls: usize,
}

impl RangeRead for VecReader {
    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> std::io::Result<usize> {
        self.calls += 1;
        let start = (offset as usize).min(self.bytes.len());
        let n = buf.len().min(self.bytes.len() - start);
        buf[..n].copy_from_slice(&self.bytes[start..start + n]);
        Ok(n)
    }
    fn size(&self) -> Option<u64> {
        Some(self.bytes.len() as u64)
    }
}

const CASES: &[(&str, u32, Format)] = &[
    ("lrcp_7layers_512.j2k", 2, Format::Htj2k),
    ("lrcp_7layers_512.j2k", 4, Format::Part1),
    ("lrcp_7layers_512.j2k", 1, Format::Jph),
    ("rgba_lrcp.j2k", 3, Format::Htj2k),
    ("opj_lrcp_tiles_plt.j2k", 2, Format::Htj2k),
    ("lrcp_sop_eph.j2k", 3, Format::Part1),
    ("rlcp_layers.j2k", 2, Format::Htj2k),
    ("lrcp_tiles.jp2", 1, Format::Htj2k),
];

#[test]
fn identical_to_native() {
    assert!(j2k_fetch::has_http());
    let server = Server::start();
    for &(name, discard, format) in CASES {
        let want = native(name, discard, format);
        let o = fixed(discard, format);
        let bytes = std::fs::read(data(name)).unwrap();
        let mut reader = VecReader { bytes: bytes.clone(), calls: 0 };
        let results = [
            ("file", fetch_file(data(name), &o)),
            ("memory", fetch_memory(&bytes, &o)),
            ("reader", fetch_with(&mut reader, &o)),
            ("http", fetch_url(&format!("{}/range/{}", server.base, name), &o)),
            ("fetch()", fetch(data(name).to_str().unwrap(), &o)),
        ];
        for (label, r) in results {
            let image = r.unwrap_or_else(|e| panic!("{} {}: {}", name, label, e));
            assert!(image.data == want, "{} d={} {:?} {}: differs from native", name, discard, format, label);
            assert!(image.width > 0 && image.height > 0);
            let want_order = if name.starts_with("rlcp") { "RLCP" } else { "LRCP" };
            assert_eq!(image.progression, want_order, "{} {}", name, label);
            assert!(image.layers >= 1);
            assert_eq!(image.levels_before - image.levels_after, discard);
            assert!(!image.reason.is_empty());
            if label == "reader" {
                assert_eq!(image.requests as usize, reader.calls, "{}: requests", name);
            }
        }
    }
}

#[test]
fn adaptive_walk_reads_less() {
    let server = Server::start();
    let image = fetch_url(&format!("{}/range/lrcp_7layers_512.j2k", server.base), &Options::discard(3)).unwrap();
    assert!(image.bytes_read < image.source_size, "read {} of {}", image.bytes_read, image.source_size);
    assert!(!image.strategy.is_empty());
}

#[test]
fn concurrent_fetches() {
    let server = Server::start();
    let want = native("lrcp_7layers_512.j2k", 2, Format::Htj2k);
    let url = format!("{}/range/lrcp_7layers_512.j2k", server.base);
    std::thread::scope(|s| {
        let handles: Vec<_> = (0..8)
            .map(|k| {
                let url = url.clone();
                s.spawn(move || {
                    let o = fixed(2, Format::Htj2k);
                    if k % 2 == 0 { fetch_url(&url, &o) } else { fetch_file(data("lrcp_7layers_512.j2k"), &o) }
                })
            })
            .collect();
        for h in handles {
            assert!(h.join().unwrap().unwrap().data == want);
        }
    });
}

struct FailingReader;
impl RangeRead for FailingReader {
    fn read_at(&mut self, _: u64, _: &mut [u8]) -> std::io::Result<usize> {
        Err(std::io::Error::new(std::io::ErrorKind::Other, "network down"))
    }
}

struct PanickingReader;
impl RangeRead for PanickingReader {
    fn read_at(&mut self, _: u64, _: &mut [u8]) -> std::io::Result<usize> {
        panic!("boom")
    }
}

#[test]
fn unreduced_fallback() {
    let mut o = Options::discard(1);
    let e = fetch_file(data("tilepart_cod.j2k"), &o).expect_err("should fail").to_string();
    assert!(e.contains("tile-part"), "{}", e);
    o.unreduced_fallback = true;
    o.progression = j2k_fetch::Progression::Rlcp;
    let image = fetch_file(data("tilepart_cod.j2k"), &o).expect("fallback");
    assert!(!image.reduced && image.strategy == "whole_file_unreduced" && image.width == 256);
    let ok = fetch_file(data("lrcp_layers.j2k"), &o).expect("reduced");
    assert!(ok.reduced && ok.width == 128);
}

#[test]
fn layer_ladder() {
    let mut o = Options::discard(2);
    o.format = j2k_fetch::Format::Part1;
    o.whole_file_below = 0;
    let exact = fetch_file(data("sl_ladder_512.j2k"), &o).expect("ladder");
    assert!(exact.layer_ladder && exact.strategy == "ladder" && exact.layers_kept == 5);
    o.use_layer_ladder = false;
    let walked = fetch_file(data("sl_ladder_512.j2k"), &o).expect("walk");
    assert!(walked.strategy == "walk" && walked.data == exact.data);
    o.use_layer_ladder = true;
    o.approximate = true;
    let approx = fetch_file(data("sl_ladder_512.j2k"), &o).expect("approximate");
    assert!(approx.layers_kept == 4 && approx.bytes_read < exact.bytes_read);
    o.approximate = false;
    o.max_layers = 2;
    assert_eq!(fetch_file(data("sl_ladder_512.j2k"), &o).expect("max_layers").layers_kept, 2);
}

#[test]
fn errors() {
    let server = Server::start();
    let o = Options::discard(1);
    let msg = |r: j2k_fetch::Result<j2k_fetch::Image>| r.expect_err("should fail").to_string();
    assert!(msg(fetch_memory(&[0u8; 100], &o)).contains("JPEG 2000"));
    assert!(msg(fetch_file("/nonexistent/nope.j2k", &o)).contains("nope.j2k"));
    assert!(msg(fetch_url(&format!("{}/range/nope.j2k", server.base), &o)).contains("404"));
    let rpcl = msg(fetch_file(data("opj_rpcl.j2k"), &o));
    assert!(rpcl.contains("RPCL") || rpcl.contains("progression"), "{}", rpcl);
    assert!(msg(fetch_with(&mut FailingReader, &o)).contains("network down"));
    assert!(msg(fetch_with(&mut PanickingReader, &o)).contains("panicked"));
    assert!(msg(fetch_url("http://a\0b", &o)).contains("NUL"));
}
