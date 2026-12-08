//! PipeWire desktop sink discovery shared by the GUI and CLI.
use serde::Deserialize;
use std::collections::HashMap;
use std::process::Command;

#[derive(Debug)]
pub struct OutputDevice {
    pub guid: String,
    pub name: String,
    pub active: bool,
}

#[derive(Deserialize)]
struct Sink {
    index: u32,
    name: String,
    description: String,
    properties: HashMap<String, String>,
}

#[derive(Deserialize)]
struct Playback {
    sink: u32,
    properties: HashMap<String, String>,
}

fn pactl(args: &[&str]) -> Result<Vec<u8>, String> {
    let output = Command::new("pactl")
        .args(args)
        .output()
        .map_err(|err| format!("Failed to run pactl: {err}"))?;
    if !output.status.success() {
        return Err(String::from_utf8_lossy(&output.stderr).trim().to_owned());
    }
    Ok(output.stdout)
}

fn device_id(name: &str) -> String {
    // Match the daemon's FNV-1a ID for names that exceed the 63-byte SHM field.
    if name.len() < 64 {
        return name.to_owned();
    }
    let hash = name
        .bytes()
        .fold(14_695_981_039_346_656_037u64, |hash, byte| {
            (hash ^ u64::from(byte)).wrapping_mul(1_099_511_628_211)
        });
    format!("pipewire:{hash:016x}")
}

pub fn output_devices() -> Result<Vec<OutputDevice>, String> {
    let sinks: Vec<Sink> = serde_json::from_slice(&pactl(&["-f", "json", "list", "sinks"])?)
        .map_err(|err| format!("Invalid pactl sink list: {err}"))?;
    let playback: Vec<Playback> =
        serde_json::from_slice(&pactl(&["-f", "json", "list", "sink-inputs"])?)
            .map_err(|err| format!("Invalid pactl playback list: {err}"))?;
    let active = playback.iter().find(|stream| {
        stream
            .properties
            .get("node.name")
            .is_some_and(|name| name == "goat_equalizer_output")
    });
    let default = if active.is_none() {
        String::from_utf8_lossy(&pactl(&["get-default-sink"])?)
            .trim()
            .to_owned()
    } else {
        String::new()
    };
    Ok(sinks
        .into_iter()
        .filter(|sink| {
            sink.name != "goat_equalizer_sink"
                && sink.properties.contains_key("device.id")
                && !sink
                    .properties
                    .get("node.virtual")
                    .is_some_and(|value| value == "true")
        })
        .map(|sink| OutputDevice {
            guid: device_id(&sink.name),
            name: sink.description,
            active: active.map_or(sink.name == default, |stream| stream.sink == sink.index),
        })
        .collect())
}
