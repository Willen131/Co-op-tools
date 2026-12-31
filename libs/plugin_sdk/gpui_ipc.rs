// Purpose: Local GPUI client codec for kernel protocol v1
// Entry: encode and decode_ack
// Layer: L3 plugin SDK
// Thread: Any, dispatch on UI thread
// Ownership: Caller supplies reusable byte buffers
// License: GPL-3.0
pub const HEADER: usize = 20;
pub const MAX_PAYLOAD: usize = 1 << 20;

#[derive(Debug, Clone, Copy)]
pub enum Command<'a> {
    Summon(u16, &'a str),
    Dismiss(u16),
    Trim(u16),
    Power(u16),
}

/// Caller writes exactly the returned bytes to the local transport.
pub fn encode(seq: u32, cmd: Command<'_>, out: &mut [u8]) -> Option<usize> {
    let (op, tool, detail, text): (u16, u16, u16, _) = match cmd {
        Command::Summon(id @ 1..=32, s) => (1, id, 0, s),
        Command::Dismiss(id @ 1..=32) => (2, id, 0, ""),
        Command::Trim(level @ 0..=2) => (3, 0, level, ""),
        Command::Power(state @ 0..=3) => (4, 0, state, ""),
        _ => return None,
    };
    if text.len() > MAX_PAYLOAD || text.as_bytes().contains(&0) {
        return None;
    }
    let frame = out.get_mut(..HEADER + text.len())?;
    frame[..6].copy_from_slice(b"COOP\x01\0");
    frame[6..8].copy_from_slice(&op.to_le_bytes());
    frame[8..10].copy_from_slice(&tool.to_le_bytes());
    frame[10..12].copy_from_slice(&detail.to_le_bytes());
    frame[12..16].copy_from_slice(&seq.to_le_bytes());
    frame[16..20].copy_from_slice(&(text.len() as u32).to_le_bytes());
    frame[HEADER..].copy_from_slice(text.as_bytes());
    Some(frame.len())
}

/// Return the kernel Status discriminant only for a matching, complete ACK.
pub fn decode_ack(seq: u32, frame: &[u8]) -> Option<u16> {
    if frame.len() != HEADER || &frame[..10] != b"COOP\x01\0\0\x80\0\0"
        || frame[12..16] != seq.to_le_bytes() || frame[16..] != [0; 4] {
        return None;
    }
    let status = u16::from_le_bytes([frame[10], frame[11]]);
    (status <= 6).then_some(status)
}

/// Run on the pipe worker. Drop the connection on any I/O or protocol error.
pub fn exchange<T: std::io::Read + std::io::Write>(
    stream: &mut T,
    seq: u32,
    cmd: Command<'_>,
    scratch: &mut [u8],
) -> std::io::Result<u16> {
    use std::io::{Error, ErrorKind};
    let len = encode(seq, cmd, scratch)
        .ok_or_else(|| Error::new(ErrorKind::InvalidInput, "invalid command or small buffer"))?;
    stream.write_all(&scratch[..len])?;
    stream.flush()?;
    let mut ack = [0u8; HEADER];
    stream.read_exact(&mut ack)?;
    decode_ack(seq, &ack).ok_or_else(|| Error::new(ErrorKind::InvalidData, "invalid kernel ACK"))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn wire() {
        let mut buf = [0; 32];
        assert_eq!(encode(123, Command::Summon(32, "ok"), &mut buf), Some(22));
        assert_eq!(&buf[..22], b"COOP\x01\0\x01\0 \0\0\0{\0\0\0\x02\0\0\0ok");
        assert!(encode(0, Command::Trim(3), &mut buf).is_none());
        assert!(encode(0, Command::Dismiss(33), &mut buf).is_none());
        assert!(encode(0, Command::Power(4), &mut buf).is_none());
        let ack = b"COOP\x01\0\0\x80\0\0\x03\0{\0\0\0\0\0\0\0";
        assert_eq!(decode_ack(123, ack), Some(3));
        assert_eq!(decode_ack(0, ack), None);
    }
}
