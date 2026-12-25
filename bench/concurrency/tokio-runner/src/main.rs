// tokio side of bench/concurrency: one binary, one subcommand per row.
//
// Every subcommand prints exactly one line of JSON on stdout, so the driver can
// append it to a CSV without parsing prose. Nothing here is tuned to win: each
// shape is the ordinary tokio way to write that shape, on default features.
//
//   rtbench spawn <n>                 [WORKERS=1|4]
//   rtbench channel-bounded <n> <bytes> [PRODUCERS=4]
//   rtbench channel-unbounded <n> <bytes> [PRODUCERS=4]
//   rtbench timer <n> <ms>
//   rtbench timer-cost <n>
//   rtbench block <n> <path>
//   rtbench cancel <n> <bytes-held>
//   rtbench echo-server <port>
//   rtbench http-server <port> <body-bytes>
//   rtbench loadgen echo <port> <conns> <reqs> <bytes>
//   rtbench loadgen http <port> <conns> <reqs> <body-bytes>

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

static COUNT: AtomicBool = AtomicBool::new(false);
static ALLOCS: AtomicU64 = AtomicU64::new(0);
static BYTES: AtomicU64 = AtomicU64::new(0);
static LIVE: AtomicU64 = AtomicU64::new(0);

struct Counting;

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        if COUNT.load(Ordering::Relaxed) {
            ALLOCS.fetch_add(1, Ordering::Relaxed);
            BYTES.fetch_add(l.size() as u64, Ordering::Relaxed);
            LIVE.fetch_add(l.size() as u64, Ordering::Relaxed);
        }
        System.alloc(l)
    }
    unsafe fn alloc_zeroed(&self, l: Layout) -> *mut u8 {
        if COUNT.load(Ordering::Relaxed) {
            ALLOCS.fetch_add(1, Ordering::Relaxed);
            BYTES.fetch_add(l.size() as u64, Ordering::Relaxed);
            LIVE.fetch_add(l.size() as u64, Ordering::Relaxed);
        }
        System.alloc_zeroed(l)
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        if COUNT.load(Ordering::Relaxed) {
            LIVE.fetch_sub(l.size() as u64, Ordering::Relaxed);
        }
        System.dealloc(p, l)
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, new: usize) -> *mut u8 {
        if COUNT.load(Ordering::Relaxed) {
            ALLOCS.fetch_add(1, Ordering::Relaxed);
            BYTES.fetch_add(new as u64, Ordering::Relaxed);
            LIVE.store(
                LIVE.load(Ordering::Relaxed)
                    .saturating_sub(l.size() as u64)
                    .saturating_add(new as u64),
                Ordering::Relaxed,
            );
        }
        System.realloc(p, l, new)
    }
}

#[global_allocator]
static ALLOC: Counting = Counting;

fn median(v: &[f64]) -> f64 {
    if v.is_empty() {
        return 0.0;
    }
    let mut s = v.to_vec();
    s.sort_by(|a, b| a.partial_cmp(b).unwrap());
    let n = s.len();
    if n % 2 == 1 {
        s[n / 2]
    } else {
        (s[n / 2 - 1] + s[n / 2]) / 2.0
    }
}

fn percentile(v: &[f64], p: f64) -> f64 {
    if v.is_empty() {
        return 0.0;
    }
    let mut s = v.to_vec();
    s.sort_by(|a, b| a.partial_cmp(b).unwrap());
    let idx = (((s.len() - 1) as f64) * p).round() as usize;
    s[idx]
}

fn workers() -> usize {
    std::env::var("WORKERS")
        .ok()
        .and_then(|v| v.parse::<usize>().ok())
        .unwrap_or(0)
}

fn rt() -> tokio::runtime::Runtime {
    let w = workers();
    let mut b = if w <= 1 {
        tokio::runtime::Builder::new_current_thread()
    } else {
        let mut m = tokio::runtime::Builder::new_multi_thread();
        m.worker_threads(if w == 0 { 4 } else { w });
        m
    };
    b.enable_all().build().unwrap()
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let cmd = args.get(1).map(|s| s.as_str()).unwrap_or("help");
    match cmd {
        "spawn" => {
            let n: usize = args[2].parse().unwrap();
            rt().block_on(bench_spawn(n));
        }
        "channel-bounded" => {
            let n: usize = args[2].parse().unwrap();
            let bytes: usize = args[3].parse().unwrap();
            let p = args.get(4).and_then(|v| v.parse().ok()).unwrap_or(4);
            rt().block_on(bench_channel(n, bytes, p, true));
        }
        "channel-unbounded" => {
            let n: usize = args[2].parse().unwrap();
            let bytes: usize = args[3].parse().unwrap();
            let p = args.get(4).and_then(|v| v.parse().ok()).unwrap_or(4);
            rt().block_on(bench_channel(n, bytes, p, false));
        }
        "timer" => {
            let n: usize = args[2].parse().unwrap();
            let ms: u64 = args[3].parse().unwrap();
            rt().block_on(bench_timer(n, ms));
        }
        "timer-cost" => {
            let n: usize = args[2].parse().unwrap();
            rt().block_on(bench_timer_cost(n));
        }
        "block" => {
            let n: usize = args[2].parse().unwrap();
            let path = args[3].clone();
            rt().block_on(bench_block(n, path));
        }
        "cancel" => {
            let n: usize = args[2].parse().unwrap();
            let held: usize = args[3].parse().unwrap();
            rt().block_on(bench_cancel(n, held));
        }
        "echo-server" => {
            let port: u16 = args[2].parse().unwrap();
            rt().block_on(echo_server(port));
        }
        "http-server" => {
            let port: u16 = args[2].parse().unwrap();
            let body: usize = args[3].parse().unwrap();
            rt().block_on(http_server(port, body));
        }
        "loadgen" => {
            let kind = args[2].clone();
            let port: u16 = args[3].parse().unwrap();
            let conns: usize = args[4].parse().unwrap();
            let reqs: usize = args[5].parse().unwrap();
            let size: usize = args[6].parse().unwrap();
            rt().block_on(loadgen(kind, port, conns, reqs, size));
        }
        other => {
            eprintln!("unknown subcommand: {}", other);
            std::process::exit(2);
        }
    }
}

async fn bench_spawn(n: usize) {
    let mut handles = Vec::with_capacity(n);
    let a0 = ALLOCS.load(Ordering::Relaxed);
    let b0 = BYTES.load(Ordering::Relaxed);
    COUNT.store(true, Ordering::Relaxed);
    let t = Instant::now();
    // SUSPEND selects how much of a task a "task that does nothing" is:
    //   0  an immediate return, which is a task that is queued and polled once
    //   1  one tokio::task::yield_now(), the cheapest scheduler round trip
    //   2  one tokio::time::sleep(0), which parks on the timer wheel and is the
    //      twin of tandem's delay(0)
    let suspend: u8 = match std::env::var("SUSPEND").unwrap_or_default().as_str() {
        "yield" => 1,
        "sleep" => 2,
        _ => 0,
    };
    for _ in 0..n {
        handles.push(tokio::spawn(async move {
            match suspend {
                1 => tokio::task::yield_now().await,
                2 => tokio::time::sleep(Duration::ZERO).await,
                _ => {}
            }
            1u64
        }));
    }
    let spawn_ms = t.elapsed().as_secs_f64() * 1e3;
    let mut sum = 0u64;
    for h in handles {
        sum += h.await.unwrap_or(0);
    }
    let total_ms = t.elapsed().as_secs_f64() * 1e3;
    let da = ALLOCS.load(Ordering::Relaxed) - a0;
    let db = BYTES.load(Ordering::Relaxed) - b0;
    COUNT.store(false, Ordering::Relaxed);
    println!(
        "{{\"row\":\"spawn\",\"n\":{},\"workers\":{},\"spawn_ms\":{:.3},\"total_ms\":{:.3},\"tasks_per_s\":{:.0},\"ns_per_task\":{:.1},\"allocs_per_task\":{:.2},\"bytes_per_task\":{:.1},\"check\":{}}}",
        n,
        if workers() <= 1 { 1 } else { workers().max(4) },
        spawn_ms,
        total_ms,
        n as f64 / (total_ms / 1e3),
        total_ms * 1e6 / n as f64,
        da as f64 / n as f64,
        db as f64 / n as f64,
        sum
    );
}

async fn bench_channel(n: usize, bytes: usize, producers: usize, bounded: bool) {
    let per = n / producers;
    let a0 = ALLOCS.load(Ordering::Relaxed);
    let b0 = BYTES.load(Ordering::Relaxed);
    COUNT.store(true, Ordering::Relaxed);
    let t = Instant::now();

    if bytes <= 8 {
        if bounded {
            let (tx, mut rx) = tokio::sync::mpsc::channel::<u64>(1024);
            let mut hs = Vec::new();
            for p in 0..producers {
                let tx = tx.clone();
                hs.push(tokio::spawn(async move {
                    for i in 0..per {
                        if tx.send((p * per + i) as u64).await.is_err() {
                            return;
                        }
                    }
                }));
            }
            drop(tx);
            let mut got = 0usize;
            while rx.recv().await.is_some() {
                got += 1;
            }
            for h in hs {
                let _ = h.await;
            }
            finish_channel("channel-bounded", n, 8, producers, t, got, a0, b0);
        } else {
            let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel::<u64>();
            let mut hs = Vec::new();
            for p in 0..producers {
                let tx = tx.clone();
                hs.push(tokio::spawn(async move {
                    for i in 0..per {
                        if tx.send((p * per + i) as u64).is_err() {
                            return;
                        }
                    }
                }));
            }
            drop(tx);
            let mut got = 0usize;
            while rx.recv().await.is_some() {
                got += 1;
            }
            for h in hs {
                let _ = h.await;
            }
            finish_channel("channel-unbounded", n, 8, producers, t, got, a0, b0);
        }
    } else if bounded {
        let (tx, mut rx) = tokio::sync::mpsc::channel::<[u8; 1024]>(1024);
        let mut hs = Vec::new();
        for _ in 0..producers {
            let tx = tx.clone();
            hs.push(tokio::spawn(async move {
                let msg = [(0x5au8); 1024];
                for _ in 0..per {
                    if tx.send(msg).await.is_err() {
                        return;
                    }
                }
            }));
        }
        drop(tx);
        let mut got = 0usize;
        while let Some(m) = rx.recv().await {
            std::hint::black_box(m[0]);
            got += 1;
        }
        for h in hs {
            let _ = h.await;
        }
        finish_channel("channel-bounded", n, 1024, producers, t, got, a0, b0);
    } else {
        let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel::<[u8; 1024]>();
        let mut hs = Vec::new();
        for _ in 0..producers {
            let tx = tx.clone();
            hs.push(tokio::spawn(async move {
                let msg = [(0x5au8); 1024];
                for _ in 0..per {
                    if tx.send(msg).is_err() {
                        return;
                    }
                }
            }));
        }
        drop(tx);
        let mut got = 0usize;
        while let Some(m) = rx.recv().await {
            std::hint::black_box(m[0]);
            got += 1;
        }
        for h in hs {
            let _ = h.await;
        }
        finish_channel("channel-unbounded", n, 1024, producers, t, got, a0, b0);
    }
}

#[allow(clippy::too_many_arguments)]
fn finish_channel(
    row: &str,
    n: usize,
    bytes: usize,
    producers: usize,
    t: Instant,
    got: usize,
    a0: u64,
    b0: u64,
) {
    let ms = t.elapsed().as_secs_f64() * 1e3;
    let da = ALLOCS.load(Ordering::Relaxed) - a0;
    let db = BYTES.load(Ordering::Relaxed) - b0;
    COUNT.store(false, Ordering::Relaxed);
    println!(
        "{{\"row\":\"{}\",\"n\":{},\"msg_bytes\":{},\"producers\":{},\"ms\":{:.3},\"msgs_per_s\":{:.0},\"ns_per_msg\":{:.1},\"allocs_per_msg\":{:.2},\"bytes_per_msg\":{:.1},\"check\":{}}}",
        row,
        n,
        bytes,
        producers,
        ms,
        got as f64 / (ms / 1e3),
        ms * 1e6 / got.max(1) as f64,
        da as f64 / got.max(1) as f64,
        db as f64 / got.max(1) as f64,
        got
    );
}

async fn bench_timer(n: usize, ms: u64) {
    let slots: Arc<Vec<AtomicU64>> = Arc::new((0..n).map(|_| AtomicU64::new(0)).collect());
    let dur = Duration::from_millis(ms);
    let t = Instant::now();
    let mut hs = Vec::with_capacity(n);
    let base = Instant::now();
    for i in 0..n {
        let s = slots.clone();
        let deadline = base + dur;
        hs.push(tokio::spawn(async move {
            tokio::time::sleep_until(tokio::time::Instant::from_std(deadline)).await;
            let late = Instant::now().saturating_duration_since(deadline);
            s[i].store(late.as_nanos() as u64 + 1, Ordering::Relaxed);
        }));
    }
    let registered_ms = t.elapsed().as_secs_f64() * 1e3;
    for h in hs {
        let _ = h.await;
    }
    let wall_ms = t.elapsed().as_secs_f64() * 1e3;
    let mut late: Vec<f64> = slots
        .iter()
        .map(|a| a.load(Ordering::Relaxed) as f64 / 1e3)
        .collect();
    let med = median(&late);
    let p99 = percentile(&late, 0.99);
    let max = late.iter().cloned().fold(0.0f64, f64::max);
    late.clear();
    println!(
        "{{\"row\":\"timer\",\"n\":{},\"sleep_ms\":{},\"registered_ms\":{:.3},\"wall_ms\":{:.3},\"late_median_us\":{:.1},\"late_p99_us\":{:.1},\"late_max_us\":{:.1},\"late_mean_us\":{:.1}}}",
        n, ms, registered_ms, wall_ms, med, p99, max, {
            let s: f64 = slots.iter().map(|a| a.load(Ordering::Relaxed) as f64).sum();
            s / (n as f64 * 1e3)
        }
    );
}

async fn bench_timer_cost(n: usize) {
    let hour = Duration::from_secs(3600);
    let t = Instant::now();
    for _ in 0..n {
        let _ = tokio::time::timeout(Duration::from_nanos(0), tokio::time::sleep(hour)).await;
    }
    let ms = t.elapsed().as_secs_f64() * 1e3;
    println!(
        "{{\"row\":\"timer-cost\",\"n\":{},\"ms\":{:.3},\"ns_per_register_cancel\":{:.1},\"per_s\":{:.0}}}",
        n,
        ms,
        ms * 1e6 / n as f64,
        n as f64 / (ms / 1e3)
    );
}

async fn bench_block(n: usize, path: String) {
    let ticks = Arc::new(AtomicU64::new(0));
    let maxgap = Arc::new(AtomicU64::new(0));
    let stop = Arc::new(AtomicBool::new(false));
    let tk = ticks.clone();
    let mg = maxgap.clone();
    let st = stop.clone();
    let ticker = tokio::spawn(async move {
        let mut last = Instant::now();
        while !st.load(Ordering::Relaxed) {
            tokio::time::sleep(Duration::from_millis(1)).await;
            let now = Instant::now();
            let gap = now.duration_since(last).as_secs_f64() * 1e3;
            last = now;
            tk.fetch_add(1, Ordering::Relaxed);
            mg.fetch_max((gap * 1e3) as u64, Ordering::Relaxed);
        }
    });
    tokio::time::sleep(Duration::from_millis(20)).await;

    let t = Instant::now();
    let mut hs = Vec::with_capacity(n);
    for _ in 0..n {
        let p = path.clone();
        hs.push(tokio::spawn(async move {
            tokio::task::spawn_blocking(move || std::fs::read(&p).map(|v| v.len()).unwrap_or(0))
                .await
                .unwrap_or(0)
        }));
    }
    let mut total_bytes = 0usize;
    for h in hs {
        total_bytes += h.await.unwrap_or(0);
    }
    let wall_ms = t.elapsed().as_secs_f64() * 1e3;
    let ticked = ticks.load(Ordering::Relaxed);
    let gap_us = maxgap.load(Ordering::Relaxed);
    stop.store(true, Ordering::Relaxed);
    let _ = ticker.await;
    println!(
        "{{\"row\":\"block\",\"n\":{},\"wall_ms\":{:.3},\"bytes\":{},\"ticks_during\":{},\"tick_max_gap_us\":{},\"ms_per_call\":{:.2}}}",
        n,
        wall_ms,
        total_bytes,
        ticked,
        gap_us,
        wall_ms / n as f64
    );
}

async fn bench_cancel(n: usize, held: usize) {
    COUNT.store(true, Ordering::Relaxed);
    tokio::time::sleep(Duration::from_millis(5)).await;
    let live0 = LIVE.load(Ordering::Relaxed);
    let ticks = Arc::new(AtomicU64::new(0));
    let mut hs = Vec::with_capacity(n);
    for _ in 0..n {
        let tk = ticks.clone();
        hs.push(tokio::spawn(async move {
            let buf = vec![7u8; held];
            loop {
                tokio::time::sleep(Duration::from_millis(1)).await;
                tk.fetch_add(1, Ordering::Relaxed);
                std::hint::black_box(buf[0]);
            }
        }));
    }
    tokio::time::sleep(Duration::from_millis(100)).await;
    let live_running = LIVE.load(Ordering::Relaxed).saturating_sub(live0);
    let ticks_before = ticks.load(Ordering::Relaxed);

    let t = Instant::now();
    for h in &hs {
        h.abort();
    }
    for h in hs {
        let _ = h.await;
    }
    let abort_us = t.elapsed().as_secs_f64() * 1e6;
    let ticks_at_abort = ticks.load(Ordering::Relaxed);

    tokio::time::sleep(Duration::from_millis(200)).await;
    let ticks_after = ticks.load(Ordering::Relaxed);
    let live_after = LIVE.load(Ordering::Relaxed).saturating_sub(live0);
    tokio::time::sleep(Duration::from_millis(5)).await;
    let live_quiescent = LIVE.load(Ordering::Relaxed).saturating_sub(live0);
    COUNT.store(false, Ordering::Relaxed);
    println!(
        "{{\"row\":\"cancel\",\"n\":{},\"held_bytes\":{},\"ticks_before\":{},\"ticks_at_abort\":{},\"ticks_after\":{},\"abort_us\":{:.1},\"live_running\":{},\"live_after\":{},\"live_quiescent\":{},\"stopped\":{}}}",
        n,
        held,
        ticks_before,
        ticks_at_abort,
        ticks_after,
        abort_us,
        live_running,
        live_after,
        live_quiescent,
        ticks_after == ticks_at_abort
    );
}

use tokio::io::{AsyncBufReadExt, AsyncReadExt, AsyncWriteExt, BufReader};
use tokio::net::{TcpListener, TcpStream};

async fn echo_server(port: u16) {
    let l = TcpListener::bind(("127.0.0.1", port)).await.unwrap();
    println!("{{\"ready\":{}}}", port);
    loop {
        let (s, _) = match l.accept().await {
            Ok(v) => v,
            Err(_) => continue,
        };
        tokio::spawn(async move {
            let (mut r, mut w) = s.into_split();
            let mut buf = vec![0u8; 65536];
            loop {
                match r.read(&mut buf).await {
                    Ok(0) | Err(_) => break,
                    Ok(n) => {
                        if w.write_all(&buf[..n]).await.is_err() {
                            break;
                        }
                    }
                }
            }
        });
    }
}

async fn http_server(port: u16, body: usize) {
    let body = vec![b'a'; body];
    let mut resp = format!(
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: {}\r\n\r\n",
        body.len()
    )
    .into_bytes();
    resp.extend_from_slice(&body);
    let resp = Arc::new(resp);
    let l = TcpListener::bind(("127.0.0.1", port)).await.unwrap();
    println!("{{\"ready\":{}}}", port);
    loop {
        let (s, _) = match l.accept().await {
            Ok(v) => v,
            Err(_) => continue,
        };
        let resp = resp.clone();
        tokio::spawn(async move {
            let (r, mut w) = s.into_split();
            let mut r = BufReader::new(r);
            let mut line = String::new();
            loop {
                // request line + headers, one line at a time; an empty line ends them
                loop {
                    line.clear();
                    match r.read_line(&mut line).await {
                        Ok(0) | Err(_) => return,
                        Ok(_) => {
                            if line == "\r\n" || line == "\n" {
                                break;
                            }
                        }
                    }
                }
                if w.write_all(&resp).await.is_err() {
                    return;
                }
            }
        });
    }
}

async fn loadgen(kind: String, port: u16, conns: usize, reqs: usize, size: usize) {
    let barrier = Arc::new(tokio::sync::Barrier::new(conns + 1));
    let mut hs = Vec::with_capacity(conns);
    let connect_failures = Arc::new(AtomicU64::new(0));
    for _ in 0..conns {
        let b = barrier.clone();
        let k = kind.clone();
        let cf = connect_failures.clone();
        hs.push(tokio::spawn(async move {
            let s = match TcpStream::connect(("127.0.0.1", port)).await {
                Ok(s) => s,
                Err(_) => {
                    cf.fetch_add(1, Ordering::Relaxed);
                    b.wait().await;
                    return 0usize;
                }
            };
            let _ = s.set_nodelay(true);
            let (r, mut w) = s.into_split();
            let mut r = BufReader::new(r);
            b.wait().await;
            let payload = vec![b'p'; size];
            let mut back = vec![0u8; size];
            let mut done = 0usize;
            for _ in 0..reqs {
                if k == "echo" {
                    if w.write_all(&payload).await.is_err() {
                        break;
                    }
                    if r.read_exact(&mut back).await.is_err() {
                        break;
                    }
                    done += 1;
                } else {
                    let req = format!(
                        "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: keep-alive\r\n\r\n"
                    );
                    if w.write_all(req.as_bytes()).await.is_err() {
                        break;
                    }
                    // status line + headers, then exactly `size` bytes of body
                    let mut len = 0usize;
                    let mut line = String::new();
                    loop {
                        line.clear();
                        match r.read_line(&mut line).await {
                            Ok(0) | Err(_) => return done,
                            Ok(_) => {
                                if line.starts_with("Content-Length:") {
                                    len = line[15..].trim().parse().unwrap_or(0);
                                }
                                if line == "\r\n" || line == "\n" {
                                    break;
                                }
                            }
                        }
                    }
                    let mut body = vec![0u8; len];
                    if r.read_exact(&mut body).await.is_err() {
                        break;
                    }
                    done += 1;
                }
            }
            done
        }));
    }
    barrier.wait().await;
    let t = Instant::now();
    let mut total = 0usize;
    for h in hs {
        total += h.await.unwrap_or(0);
    }
    let ms = t.elapsed().as_secs_f64() * 1e3;
    println!(
        "{{\"row\":\"loadgen\",\"kind\":\"{}\",\"conns\":{},\"reqs\":{},\"size\":{},\"wall_ms\":{:.3},\"requests\":{},\"rps\":{:.0},\"mb_per_s\":{:.1},\"connect_failures\":{}}}",
        kind,
        conns,
        reqs,
        size,
        ms,
        total,
        total as f64 / (ms / 1e3),
        (total as f64 * size as f64) / (ms / 1e3) / 1e6,
        connect_failures.load(Ordering::Relaxed)
    );
}
