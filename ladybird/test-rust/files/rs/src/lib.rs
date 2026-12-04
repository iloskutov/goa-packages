use std::collections::HashMap;
use std::sync::{Arc, Mutex, Condvar, mpsc};
use std::thread;
use std::time::{Duration, Instant};

thread_local! {
    static COUNTER: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
}

#[unsafe(no_mangle)]
pub extern "C" fn rust_test() -> i32 {
    println!("rust: hello from std");

    let mut map = HashMap::new();
    for i in 0..1000 { map.insert(format!("key{i}"), i); }
    println!("rust: hashmap has {} entries, key500 -> {:?}", map.len(), map.get("key500"));

    let shared = Arc::new((Mutex::new(0u64), Condvar::new()));
    let (tx, rx) = mpsc::channel();
    let handles: Vec<_> = (0..4).map(|t| {
        let shared = shared.clone();
        let tx = tx.clone();
        thread::spawn(move || {
            for _ in 0..10000 {
                *shared.0.lock().unwrap() += 1;
            }
            COUNTER.with(|c| c.set(c.get() + t));
            shared.1.notify_all();
            tx.send(t).unwrap();
        })
    }).collect();
    for h in handles { h.join().unwrap(); }
    let mut got: Vec<u32> = rx.try_iter().collect();
    got.sort();
    println!("rust: threads done, counter = {}, messages = {:?}", *shared.0.lock().unwrap(), got);

    let start = Instant::now();
    thread::sleep(Duration::from_millis(50));
    println!("rust: slept {:?}", start.elapsed());

    let r = std::panic::catch_unwind(|| 1);
    println!("rust: catch_unwind {:?}", r.is_ok());
    0
}
