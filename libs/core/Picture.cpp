#include "core/Picture.h"

#include "core/Errors.h"

#include <QtEndian>

#include <array>

namespace Smith {

namespace {

// The XWD header: 25 big-endian 32-bit fields, then the window's name.
enum XwdField {
  HeaderSize,
  FileVersion,
  PixmapFormat,
  PixmapDepth,
  PixmapWidth,
  PixmapHeight,
  XOffset,
  ByteOrder,
  BitmapUnit,
  BitmapBitOrder,
  BitmapPad,
  BitsPerPixel,
  BytesPerLine,
  VisualClass,
  RedMask,
  GreenMask,
  BlueMask,
  BitsPerRgb,
  ColormapEntries,
  NColors,
  XwdFields = 25,
};

constexpr quint32 XWD_VERSION = 7;
constexpr quint32 Z_PIXMAP = 2;
constexpr quint32 TRUE_COLOR = 4;
constexpr quint32 DIRECT_COLOR = 5;
// An XWDColor: pixel, red, green, blue, flags, pad.
constexpr int XWD_COLOR_BYTES = 12;
// Bigger than any screen Xvfb is started with, so a bad header can't ask for gigabytes.
constexpr int MAX_SIDE = 16384;

// How to get one 8-bit channel out of a pixel value.
struct Channel {
  int shift = 0;
  quint32 max = 0;

  explicit Channel(quint32 mask) {
    if (mask == 0) {
      return;
    }
    while (!(mask & 1)) {
      mask >>= 1;
      shift++;
    }
    max = mask;
  }

  char of(quint32 pixel) const { return max == 0 ? char(0) : char(((pixel >> shift) & max) * 255 / max); }
};

SmithError notReadable(const QString& why) {
  return SmithError("The screenshot couldn't be read: " + why);
}

std::array<quint32, 256> crcTable() {
  std::array<quint32, 256> table{};
  for (quint32 n = 0; n < 256; n++) {
    quint32 c = n;
    for (int k = 0; k < 8; k++) {
      c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    table[n] = c;
  }
  return table;
}

quint32 crc32(const QByteArray& data) {
  static const std::array<quint32, 256> table = crcTable();
  quint32 c = 0xFFFFFFFFu;
  for (const char byte : data) {
    c = table[(c ^ quint8(byte)) & 0xFF] ^ (c >> 8);
  }
  return c ^ 0xFFFFFFFFu;
}

QByteArray bigEndian(quint32 value) {
  QByteArray bytes(4, '\0');
  qToBigEndian(value, bytes.data());
  return bytes;
}

QByteArray chunk(const char* type, const QByteArray& data) {
  const QByteArray body = QByteArray(type) + data;
  return bigEndian(quint32(data.size())) + body + bigEndian(crc32(body));
}

} // namespace

Picture pictureFromXwd(const QByteArray& data) {
  if (data.size() < XwdFields * 4) {
    throw notReadable("the file is too short.");
  }
  quint32 field[XwdFields];
  for (int i = 0; i < XwdFields; i++) {
    field[i] = qFromBigEndian<quint32>(data.constData() + i * 4);
  }
  if (field[FileVersion] != XWD_VERSION || field[PixmapFormat] != Z_PIXMAP) {
    throw notReadable("it isn't an XWD picture this can read.");
  }
  if (field[VisualClass] != TRUE_COLOR && field[VisualClass] != DIRECT_COLOR) {
    throw notReadable("the screen doesn't use true colour.");
  }
  const quint32 bpp = field[BitsPerPixel];
  if (bpp != 16 && bpp != 24 && bpp != 32) {
    throw notReadable(QString("%1 bits a pixel isn't supported.").arg(bpp));
  }
  const quint32 width = field[PixmapWidth];
  const quint32 height = field[PixmapHeight];
  const quint32 stride = field[BytesPerLine];
  if (width == 0 || height == 0 || width > MAX_SIDE || height > MAX_SIDE || stride < width * (bpp / 8)) {
    throw notReadable("its size makes no sense.");
  }
  const qint64 start = qint64(field[HeaderSize]) + qint64(field[NColors]) * XWD_COLOR_BYTES;
  if (field[HeaderSize] < XwdFields * 4 || start + qint64(stride) * height > data.size()) {
    throw notReadable("the file is shorter than its header says.");
  }
  const bool msbFirst = field[ByteOrder] != 0;
  const int bytesPerPixel = int(bpp / 8);
  const Channel red(field[RedMask]);
  const Channel green(field[GreenMask]);
  const Channel blue(field[BlueMask]);

  Picture picture{int(width), int(height), QByteArray(int(width * height * 3), '\0')};
  char* out = picture.rgb.data();
  for (int y = 0; y < picture.height; y++) {
    const auto* row = reinterpret_cast<const quint8*>(data.constData() + start + qint64(stride) * y);
    for (int x = 0; x < picture.width; x++) {
      const quint8* p = row + x * bytesPerPixel;
      quint32 pixel = 0;
      for (int b = 0; b < bytesPerPixel; b++) {
        const int at = msbFirst ? b : bytesPerPixel - 1 - b;
        pixel = (pixel << 8) | p[at];
      }
      *out++ = red.of(pixel);
      *out++ = green.of(pixel);
      *out++ = blue.of(pixel);
    }
  }
  return picture;
}

QRect drawnArea(const Picture& picture) {
  int left = picture.width;
  int right = -1;
  int top = picture.height;
  int bottom = -1;
  const char* p = picture.rgb.constData();
  for (int y = 0; y < picture.height; y++) {
    for (int x = 0; x < picture.width; x++, p += 3) {
      if (p[0] || p[1] || p[2]) {
        left = std::min(left, x);
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = std::max(bottom, y);
      }
    }
  }
  return right < 0 ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
}

Picture cropped(const Picture& picture, const QRect& area) {
  const QRect part = area.intersected(QRect(0, 0, picture.width, picture.height));
  Picture out{part.width(), part.height(), QByteArray()};
  out.rgb.reserve(part.width() * part.height() * 3);
  for (int y = part.top(); y <= part.bottom(); y++) {
    out.rgb.append(picture.rgb.constData() + (y * picture.width + part.left()) * 3, part.width() * 3);
  }
  return out;
}

QByteArray pngOf(const Picture& picture) {
  // Each row starts with its filter type: 0, none.
  QByteArray raw;
  raw.reserve(picture.height * (picture.width * 3 + 1));
  for (int y = 0; y < picture.height; y++) {
    raw.append('\0');
    raw.append(picture.rgb.constData() + y * picture.width * 3, picture.width * 3);
  }
  QByteArray header = bigEndian(quint32(picture.width)) + bigEndian(quint32(picture.height));
  // 8 bits a channel, RGB, deflate, no filtering choice, not interlaced.
  header.append(char(8)).append(char(2)).append(char(0)).append(char(0)).append(char(0));
  // qCompress gives a zlib stream after 4 bytes of length, and a PNG's image data is a zlib stream.
  const QByteArray compressed = qCompress(raw).mid(4);
  return QByteArray("\x89PNG\r\n\x1a\n", 8) + chunk("IHDR", header) + chunk("IDAT", compressed) + chunk("IEND", {});
}

} // namespace Smith
