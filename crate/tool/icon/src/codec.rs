//! The bytes of the image files the platforms read. PNG comes from the `image`
//! crate; BMP, the frames of an `.ico` and the blocks of an `.icns` are written
//! straight into a buffer, so no encoder is pulled in for them.

use image::{ExtendedColorType, ImageEncoder, RgbaImage, codecs::png::PngEncoder};

use crate::error::Result;

/// The PNG of an image, with its alpha channel.
pub(crate) fn png(img: &RgbaImage) -> Result<Vec<u8>> {
  let mut out = Vec::new();
  PngEncoder::new(&mut out).write_image(
    img.as_raw(),
    img.width(),
    img.height(),
    ExtendedColorType::Rgba8,
  )?;
  Ok(out)
}

/// The PNG of an image without its alpha channel: the pixels are already
/// opaque, this only drops the channel, which is what the App Store wants.
pub(crate) fn png_rgb(img: &RgbaImage) -> Result<Vec<u8>> {
  let (width, height) = (img.width(), img.height());
  let mut rgb = Vec::with_capacity(width as usize * height as usize * 3);
  for pixel in img.pixels() {
    rgb.extend_from_slice(&pixel.0[..3]);
  }
  let mut out = Vec::new();
  PngEncoder::new(&mut out).write_image(&rgb, width, height, ExtendedColorType::Rgb8)?;
  Ok(out)
}

/// A BMP file of an image, 24 bit: it carries no alpha, so a pixel that is not
/// opaque is laid over white. The installer kits that take a bitmap read this
/// one and only this one.
pub(crate) fn bmp(img: &RgbaImage) -> Vec<u8> {
  const HEAD: usize = 14 + 40;
  let (width, height) = img.dimensions();
  // A row ends on a multiple of four bytes.
  let stride = (width as usize * 3 + 3) & !3;
  let data_len = stride * height as usize;
  let total = HEAD + data_len;
  let mut out = vec![0; total];
  out[..2].copy_from_slice(b"BM");
  out[2..6].copy_from_slice(&(total as u32).to_le_bytes());
  out[10..12].copy_from_slice(&(HEAD as u16).to_le_bytes());
  out[14..18].copy_from_slice(&40u32.to_le_bytes());
  out[18..22].copy_from_slice(&(width as i32).to_le_bytes());
  out[22..26].copy_from_slice(&(height as i32).to_le_bytes());
  out[26..28].copy_from_slice(&1u16.to_le_bytes());
  out[28..30].copy_from_slice(&24u16.to_le_bytes());
  out[34..38].copy_from_slice(&(data_len as u32).to_le_bytes());
  // The rows come bottom up.
  for (y, row) in img.rows().enumerate() {
    let at = HEAD + (height as usize - 1 - y) * stride;
    for (x, pixel) in row.enumerate() {
      let [r, g, b, a] = pixel.0;
      let over =
        |channel: u8| ((channel as u32 * a as u32 + 255 * (255 - a as u32) + 127) / 255) as u8;
      out[at + x * 3..at + x * 3 + 3].copy_from_slice(&[over(b), over(g), over(r)]);
    }
  }
  out
}

/// One frame of an `.ico` as a DIB: the header carries twice the height, the
/// rows come bottom up in BGRA, and the AND mask after them marks the
/// transparent pixels. Windows reads a DIB frame at every size on every
/// version, a PNG one only where the frame is large.
pub(crate) fn dib(img: &RgbaImage) -> Vec<u8> {
  let (width, height) = img.dimensions();
  let (w, h) = (width as usize, height as usize);
  // A row of the mask holds a bit a pixel and ends on a multiple of four
  // bytes.
  let mask_stride = w.div_ceil(32) * 4;
  let pix_len = w * h * 4;
  let total = 40 + pix_len + mask_stride * h;
  let mut out = vec![0u8; total];
  out[..4].copy_from_slice(&40u32.to_le_bytes());
  out[4..8].copy_from_slice(&(width as i32).to_le_bytes());
  out[8..12].copy_from_slice(&(height as i32 * 2).to_le_bytes());
  out[12..14].copy_from_slice(&1u16.to_le_bytes());
  out[14..16].copy_from_slice(&32u16.to_le_bytes());
  // BI_RGB, then the size of the pixels with the mask.
  out[20..24].copy_from_slice(&((pix_len + mask_stride * h) as u32).to_le_bytes());
  // The resolution and the colours stay at their default; the padding of the
  // mask stays zero.
  let mask_at = 40 + pix_len;
  for (y, row) in img.rows().enumerate() {
    // The rows come bottom up, the mask in the same order after them.
    let pix_at = 40 + (h - 1 - y) * w * 4;
    let mask_row = mask_at + (h - 1 - y) * mask_stride;
    for (x, pixel) in row.enumerate() {
      let [r, g, b, a] = pixel.0;
      out[pix_at + x * 4..pix_at + x * 4 + 4].copy_from_slice(&[b, g, r, a]);
      if a == 0 {
        out[mask_row + x / 8] |= 0x80 >> (x % 8);
      }
    }
  }
  out
}

/// The `.ico` of Windows: a directory of frames and the frames after it.
/// `frame_li` holds the side and the bytes of each, a DIB or a PNG.
pub(crate) fn ico(frame_li: &[(u32, Vec<u8>)]) -> Vec<u8> {
  let head = 6 + 16 * frame_li.len();
  let mut out =
    Vec::with_capacity(head + frame_li.iter().map(|(_, data)| data.len()).sum::<usize>());
  out.extend_from_slice(&0u16.to_le_bytes());
  out.extend_from_slice(&1u16.to_le_bytes());
  out.extend_from_slice(&(frame_li.len() as u16).to_le_bytes());
  let mut offset = head as u32;
  for (side, data) in frame_li {
    // A 256 frame is written as 0 in its directory entry.
    let edge = if *side == 256 { 0 } else { *side as u8 };
    out.extend_from_slice(&[edge, edge, 0, 0]);
    out.extend_from_slice(&1u16.to_le_bytes());
    out.extend_from_slice(&32u16.to_le_bytes());
    out.extend_from_slice(&(data.len() as u32).to_le_bytes());
    out.extend_from_slice(&offset.to_le_bytes());
    offset += data.len() as u32;
  }
  for (_, data) in frame_li {
    out.extend_from_slice(data);
  }
  out
}

/// The `.icns` of macOS: a header and a block per frame, each a PNG. The
/// Retina blocks repeat the PNG of a block before them.
pub(crate) fn icns(block_li: &[(&str, &[u8])]) -> Vec<u8> {
  let total = 8
    + block_li
      .iter()
      .map(|(_, payload)| 8 + payload.len())
      .sum::<usize>();
  let mut out = Vec::with_capacity(total);
  out.extend_from_slice(b"icns");
  out.extend_from_slice(&(total as u32).to_be_bytes());
  for (kind, payload) in block_li {
    out.extend_from_slice(kind.as_bytes());
    out.extend_from_slice(&((8 + payload.len()) as u32).to_be_bytes());
    out.extend_from_slice(payload);
  }
  out
}
