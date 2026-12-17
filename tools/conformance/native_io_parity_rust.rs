// native_io_parity_rust.rs — Rust reference oracle for live POSIX I/O parity
//
// Executes the exact same four observable real-I/O workloads as
// tools/conformance/native_io_parity.c on the matching OS target so C and Rust
// observable outputs and open-FD deltas can be compared directly, independent
// of the 363-fixture deterministic LabRuntime DSL.
//
// SPDX-License-Identifier: MIT

use std::fs::{self, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::net::{Shutdown, TcpListener, TcpStream};
use std::os::unix::net::UnixStream;
use std::process::{Command, Stdio};
use std::thread;
use std::time::Duration;

fn count_open_fds() -> i32 {
    let mut count = 0i32;
    for fd in 0..1024 {
        // Safe libc-free check via /dev/fd or fcntl-like probe: use /dev/fd if available,
        // otherwise count via dup check avoided; fall back to /proc/self/fd on Linux.
        let _ = fd;
    }
    if let Ok(entries) = fs::read_dir("/proc/self/fd") {
        for e in entries.flatten() {
            let _ = e;
            count += 1;
        }
        return count;
    }
    if let Ok(entries) = fs::read_dir("/dev/fd") {
        for e in entries.flatten() {
            let _ = e;
            count += 1;
        }
        return count;
    }
    0
}

fn run_tcp_workload() -> (String, bool, bool, bool) {
    // 1a. 3-chunk fragmented loopback transfer + EOF
    let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
    let addr = listener.local_addr().expect("local_addr");
    let srv = thread::spawn(move || {
        let (mut conn, _) = listener.accept().expect("accept");
        let _ = conn.set_nodelay(true);
        for chunk in [b"alpha|".as_slice(), b"beta|".as_slice(), b"gamma".as_slice()] {
            conn.write_all(chunk).expect("write chunk");
            thread::sleep(Duration::from_millis(1));
        }
        let _ = conn.shutdown(Shutdown::Write);
    });
    let mut cli = TcpStream::connect(addr).expect("connect");
    let mut payload = Vec::new();
    let mut tmp = [0u8; 5];
    let eof = loop {
        match cli.read(&mut tmp).expect("read") {
            0 => break true,
            n => payload.extend_from_slice(&tmp[..n]),
        }
    };
    drop(cli);
    srv.join().expect("join");

    // 1b. Deadline timeout against silent peer
    let sl = TcpListener::bind("127.0.0.1:0").expect("bind silent");
    let saddr = sl.local_addr().expect("saddr");
    let (done_tx, done_rx) = std::sync::mpsc::channel::<()>();
    let ssrv = thread::spawn(move || {
        let (_conn, _) = sl.accept().expect("accept silent");
        let _ = done_rx.recv_timeout(Duration::from_millis(500));
    });
    let mut tcli = TcpStream::connect(saddr).expect("connect silent");
    tcli.set_read_timeout(Some(Duration::from_millis(30)))
        .expect("timeout");
    let mut b = [0u8; 8];
    let timed_out = matches!(
        tcli.read(&mut b),
        Err(ref e) if e.kind() == io::ErrorKind::WouldBlock || e.kind() == io::ErrorKind::TimedOut
    );
    drop(tcli);
    let _ = done_tx.send(());
    ssrv.join().expect("join silent");

    // 1c. Cross-thread wakeup race on real OS pipe/socketpair
    let (mut rx, mut tx) = UnixStream::pair().expect("pair");
    let wthr = thread::spawn(move || {
        thread::sleep(Duration::from_millis(8));
        tx.write_all(b"WAKE").expect("wake write");
    });
    let mut got = [0u8; 4];
    rx.read_exact(&mut got).expect("wake read");
    drop(rx);
    wthr.join().expect("wake join");

    (
        String::from_utf8(payload).expect("utf8"),
        eof,
        timed_out,
        &got == b"WAKE",
    )
}

fn run_file_workload() -> (u32, u32, bool, bool) {
    let dir = std::env::temp_dir().join(format!("asx_rust_parity_{}", std::process::id()));
    fs::create_dir_all(&dir).expect("mkdir");
    let sample = dir.join("sample.txt");
    let missing = dir.join("nope.txt");
    let mut f = OpenOptions::new()
        .create(true)
        .truncate(true)
        .read(true)
        .write(true)
        .open(&sample)
        .expect("open");
    f.write_all(b"line1\nline2\n").expect("write");
    f.seek(SeekFrom::Start(0)).expect("seek");
    let mut total = 0u32;
    let mut chunks = 0u32;
    let mut buf = [0u8; 4];
    let eof = loop {
        match f.read(&mut buf).expect("read") {
            0 => break true,
            n => {
                total += n as u32;
                chunks += 1;
            }
        }
    };
    drop(f);
    let not_found = matches!(
        fs::File::open(&missing),
        Err(ref e) if e.kind() == io::ErrorKind::NotFound
    );
    let _ = fs::remove_file(&sample);
    let _ = fs::remove_dir(&dir);
    (total, chunks, eof, not_found)
}

fn run_subprocess_workload() -> (String, i32, bool) {
    let out1 = Command::new("/bin/sh")
        .args(["-c", "printf 'hello-subproc'"])
        .output()
        .expect("spawn 1");
    assert!(out1.status.success());
    let stdout_str = String::from_utf8(out1.stdout).expect("utf8");

    let out2 = Command::new("/bin/sh")
        .args(["-c", "exit 42"])
        .output()
        .expect("spawn 2");
    let exit_42 = out2.status.code().unwrap_or(-1);

    let mut child = Command::new("/bin/sh")
        .args(["-c", "sleep 5"])
        .stdout(Stdio::null())
        .spawn()
        .expect("spawn 3");
    child.kill().expect("kill");
    let st3 = child.wait().expect("wait");
    let cancel_killed = !st3.success();

    (stdout_str, exit_42, cancel_killed)
}

fn run_http_workload() -> (i32, String, bool) {
    let listener = TcpListener::bind("127.0.0.1:0").expect("bind http");
    let addr = listener.local_addr().expect("http addr");
    let srv = thread::spawn(move || {
        let (mut conn, _) = listener.accept().expect("accept http");
        let mut req = [0u8; 128];
        let _ = conn.read(&mut req);
        conn.write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\n")
            .expect("hdr");
        thread::sleep(Duration::from_millis(2));
        conn.write_all(b"hello-world").expect("body");
        let _ = conn.shutdown(Shutdown::Write);
    });
    let mut cli = TcpStream::connect(addr).expect("connect http");
    cli.write_all(b"GET /ok HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")
        .expect("req");
    let mut raw = String::new();
    cli.read_to_string(&mut raw).expect("resp");
    drop(cli);
    srv.join().expect("join http");
    let status = if raw.starts_with("HTTP/1.1 200") { 200 } else { 0 };
    let body = raw
        .split_once("\r\n\r\n")
        .map(|(_, b)| b.to_string())
        .unwrap_or_default();

    // Slow peer timeout
    let sl = TcpListener::bind("127.0.0.1:0").expect("bind slow");
    let saddr = sl.local_addr().expect("slow addr");
    let (done_tx, done_rx) = std::sync::mpsc::channel::<()>();
    let ssrv = thread::spawn(move || {
        let (_conn, _) = sl.accept().expect("accept slow");
        let _ = done_rx.recv_timeout(Duration::from_millis(500));
    });
    let mut scli = TcpStream::connect(saddr).expect("connect slow");
    scli.set_read_timeout(Some(Duration::from_millis(30)))
        .expect("slow timeout");
    let mut b = [0u8; 8];
    let slow_timeout = matches!(
        scli.read(&mut b),
        Err(ref e) if e.kind() == io::ErrorKind::WouldBlock || e.kind() == io::ErrorKind::TimedOut
    );
    drop(scli);
    let _ = done_tx.send(());
    ssrv.join().expect("join slow");

    (status, body, slow_timeout)
}

fn main() {
    let fd_before = count_open_fds();
    let (tcp_payload, tcp_eof, tcp_timeout, tcp_wakeup) = run_tcp_workload();
    let (file_bytes, file_chunks, file_eof, file_not_found) = run_file_workload();
    let (sub_stdout, sub_exit42, sub_cancel_killed) = run_subprocess_workload();
    let (http_status, http_body, http_slow_timeout) = run_http_workload();
    let fd_after = count_open_fds();

    println!("{{");
    println!("  \"impl\": \"rust\",");
    println!("  \"workloads\": {{");
    println!(
        "    \"tcp_loopback\": {{\"payload\": \"{}\", \"eof\": {}, \"timeout\": {}, \"wakeup\": {}}},",
        tcp_payload, tcp_eof, tcp_timeout, tcp_wakeup
    );
    println!(
        "    \"file_io\": {{\"bytes\": {}, \"short_read_chunks\": {}, \"eof\": {}, \"not_found\": {}}},",
        file_bytes, file_chunks, file_eof, file_not_found
    );
    println!(
        "    \"subprocess\": {{\"stdout\": \"{}\", \"exit_42\": {}, \"cancel_killed\": {}}},",
        sub_stdout, sub_exit42, sub_cancel_killed
    );
    println!(
        "    \"http_loopback\": {{\"status\": {}, \"body\": \"{}\", \"slow_timeout\": {}}}",
        http_status, http_body, http_slow_timeout
    );
    println!("  }},");
    println!("  \"fd_delta\": {}", fd_after - fd_before);
    println!("}}");
    assert_eq!(fd_after - fd_before, 0, "leaked file descriptors");
}
