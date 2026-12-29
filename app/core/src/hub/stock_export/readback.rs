//! Verify the private settings TAR without extracting anything.
//!
//! Accepts regular files, directories, symlinks, hard links, GNU `@LongLink`
//! (`L`/`K`) extension records for paths > 100 bytes, colons in filenames, and
//! an empty `/cache` when the live listing succeeded. Rejects trailing non-zero
//! bytes, missing parent folders, escapes, and unsupported entry types.

use super::{Error, MAX_BYTES};
use std::{
    collections::BTreeMap,
    fs::File,
    io::{self, BufReader, Read},
    path::Path,
};

const MAX_MEMBERS: usize = 16_384;
const MAX_PATH_BYTES: usize = 4096;

/// A directory is distinct from a regular file (its size) and a link.
pub(super) type Contents = BTreeMap<Vec<u8>, Option<u64>>;

fn read_long_record(entry: &mut tar::Entry<'_, BufReader<File>>) -> Result<Vec<u8>, Error> {
    let size = entry.size();
    if size == 0 || size > MAX_PATH_BYTES as u64 {
        return Err(Error::Archive);
    }
    let mut buf = Vec::with_capacity(size as usize);
    entry
        .take(size + 1)
        .read_to_end(&mut buf)
        .map_err(|_| Error::Archive)?;
    if buf.len() as u64 != size {
        return Err(Error::Archive);
    }
    if buf.last() == Some(&0) {
        buf.pop();
    }
    if buf.is_empty() {
        return Err(Error::Archive);
    }
    Ok(buf)
}

pub(super) fn check(
    path: &Path,
    cache_proven_empty: bool,
    cache_listed: bool,
) -> Result<(u64, usize, bool), Error> {
    let file = File::open(path)?;
    let bytes = file.metadata()?.len();
    if bytes > MAX_BYTES || bytes % 512 != 0 || bytes < 1024 {
        return Err(Error::Archive);
    }
    let mut archive = tar::Archive::new(BufReader::new(file));
    let mut members = Contents::new();
    let mut data = [false; 2];
    let mut pending_long_name: Option<Vec<u8>> = None;
    let mut pending_long_link: Option<Vec<u8>> = None;
    let damaged = |_: io::Error| Error::Archive;

    // Raw iteration exposes GNU @LongLink extension records, links, and special
    // files instead of letting tar silently skip or expand them.
    for item in archive.entries().map_err(damaged)?.raw(true) {
        let mut entry = item.map_err(damaged)?;
        let kind = entry.header().entry_type();
        if kind == tar::EntryType::GNULongName {
            if pending_long_name.is_some() {
                return Err(Error::Archive);
            }
            pending_long_name = Some(read_long_record(&mut entry)?);
            continue;
        }
        if kind == tar::EntryType::GNULongLink {
            if pending_long_link.is_some() {
                return Err(Error::Archive);
            }
            pending_long_link = Some(read_long_record(&mut entry)?);
            continue;
        }

        let name = pending_long_name
            .take()
            .unwrap_or_else(|| entry.path_bytes().into_owned());
        let long_link = pending_long_link.take();
        let key = name.strip_suffix(b"/").unwrap_or(&name);
        let root = match key.split(|b| *b == b'/').next() {
            Some(b"cache") => 0,
            Some(b"data") => 1,
            _ => return Err(Error::Archive),
        };
        if members.len() >= MAX_MEMBERS
            || key.len() > MAX_PATH_BYTES
            || key
                .split(|b| *b == b'/')
                .any(|p| p.is_empty() || p == b"." || p == b"..")
        {
            return Err(Error::Archive);
        }
        if key.iter().any(|b| b.is_ascii_control() || *b == b'\\') {
            return Err(Error::Unsupported);
        }

        let is_link = kind.is_symlink() || kind.is_hard_link();
        if !kind.is_file() && !kind.is_dir() && !is_link {
            return Err(Error::Unsupported);
        }
        if long_link.is_some() && !is_link {
            return Err(Error::Archive);
        }
        if (kind.is_dir() || is_link) && entry.size() != 0 {
            return Err(Error::Archive);
        }
        if (kind.is_file() || is_link) && key.len() != name.len() {
            return Err(Error::Archive);
        }
        if is_link {
            let target = long_link.unwrap_or_else(|| {
                entry
                    .link_name_bytes()
                    .map(|b| b.into_owned())
                    .unwrap_or_default()
            });
            if target.is_empty() {
                return Err(Error::Archive);
            }
            if target.iter().any(u8::is_ascii_control) {
                return Err(Error::Unsupported);
            }
        }
        if entry.size() > bytes
            || members
                .insert(key.to_vec(), kind.is_file().then_some(entry.size()))
                .is_some()
        {
            return Err(Error::Archive);
        }
        if io::copy(&mut entry, &mut io::sink()).map_err(damaged)? != entry.size() {
            return Err(Error::Archive);
        }
        if kind.is_file() && entry.size() > 0 {
            data[root] = true;
        }
    }

    if pending_long_name.is_some() || pending_long_link.is_some() {
        return Err(Error::Archive);
    }

    // tar::Archive accepts EOF after the final entry. Require the second
    // complete zero block and reject any appended non-zero data.
    let mut tail = archive.into_inner();
    let mut buf = [0u8; 8192];
    let mut padding = 0;
    loop {
        let n = tail.read(&mut buf).map_err(damaged)?;
        if n == 0 {
            break;
        }
        if buf[..n].iter().any(|b| *b != 0) {
            return Err(Error::Archive);
        }
        padding += n;
    }
    if padding < 512 || !data[1] || !(data[0] || cache_proven_empty || cache_listed) {
        return Err(Error::Archive);
    }
    for key in [b"cache".as_slice(), b"data".as_slice()] {
        if members.get(key) != Some(&None) {
            return Err(Error::Archive);
        }
    }
    for key in members.keys() {
        if let Some(i) = key.iter().rposition(|b| *b == b'/') {
            if members.get(&key[..i]) != Some(&None) {
                return Err(Error::Archive);
            }
        }
        if cache_proven_empty && key.starts_with(b"cache/") {
            return Err(Error::Changed);
        }
    }
    Ok((bytes, members.len(), cache_proven_empty))
}
