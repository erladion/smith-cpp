#pragma once

#include <QByteArray>
#include <QRect>

namespace Smith {

// An RGB picture, 3 bytes a pixel, row after row.
struct Picture {
  int width = 0;
  int height = 0;
  QByteArray rgb;
};

// Reads an XWD file (what xwd writes, and Xvfb's -fbdir screen): true-colour,
// 16, 24 or 32 bits a pixel. Throws SmithError for anything else.
Picture pictureFromXwd(const QByteArray& data);

// The smallest rectangle holding every pixel that isn't black; empty if all are.
QRect drawnArea(const Picture& picture);

Picture cropped(const Picture& picture, const QRect& area);

// The picture as a PNG file.
QByteArray pngOf(const Picture& picture);

} // namespace Smith
