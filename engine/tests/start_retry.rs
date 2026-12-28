//! Regression: a start that fails before the FFI call (interior NUL in the
//! state path) must not poison a retry — the retry must still deliver frames.
//!
//! One engine per process: this test owns the single start of this binary.

use std::path::PathBuf;
use std::time::Duration;

use octopus_engine::{take_frame_receiver, Engine, Options};

#[tokio::test]
async fn failed_start_then_retry_delivers_frames() {
    // Interior NUL: CString::new fails before any engine state is touched.
    let bad = Options {
        state_file: Some(PathBuf::from("bad\0state.bin")),
        ..Options::default()
    };
    assert!(Engine::start(&bad).is_err(), "NUL path must fail");

    // osc_udp_port 0: no UDP listener, no clash with an already-running engine.
    let good = Options {
        osc_udp_port: 0,
        state_file: Some(PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("start_retry.bin")),
        ..Options::default()
    };
    let engine = Engine::start(&good).expect("retry start must succeed");

    let mut rx = take_frame_receiver();
    let frame = tokio::time::timeout(Duration::from_secs(10), rx.recv())
        .await
        .expect("frames must flow after a retried start")
        .expect("frame sender must stay alive while the engine runs");
    assert!(!frame.is_empty());

    engine.stop();
}
