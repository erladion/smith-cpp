#pragma once

#include "tui/Keys.h"
#include "tui/Style.h"

#include <functional>
#include <optional>
#include <variant>

namespace Smith::Tui {

struct PickerItem {
  QString value;
  QString label;
  QString hint;
};

// Something else to do with an item, on ctrl+<key> (e.g. delete it). `check`
// returns why it can't be done, or the question to confirm with y/n; with
// neither, the action is chosen at once.
struct PickerAction {
  QChar key;
  QString hint;
  struct Check {
    QString ask;
    QString refuse;
  };
  std::function<Check(const PickerItem&)> check;
};

struct PickerOptions {
  // Chosen when backspace is pressed with nothing typed (e.g. "go up" in a folder browser).
  QString back;
  // Replaces the default key help line.
  QString help;
  QList<PickerAction> actions;
};

// A list moved through with ↑/↓ and narrowed down by typing.
class Picker {
public:
  struct Chosen {
    QString value;
    // The key of the action chosen; null for a plain pick.
    QChar action;
  };

  enum class Outcome { Continue, Cancel, Chose };

  Picker(const QString& title, const QList<PickerItem>& items, const QString& current = {}, const PickerOptions& options = {});

  // Applies a key: Chose (see `chosen()`), Cancel, or Continue.
  Outcome handle(const Key& key);
  const Chosen& chosen() const { return m_chosen; }

  // Content lines (without the surrounding box).
  QList<Line> lines() const;

private:
  QList<PickerItem> visible() const;
  int selected() const;

  QString m_title;
  QList<PickerItem> m_items;
  QString m_current;
  PickerOptions m_options;
  QString m_filter;
  int m_index = 0;
  struct Confirming {
    PickerItem item;
    QString ask;
    QChar action;
  };
  std::optional<Confirming> m_confirming;
  QString m_refusal;
  Chosen m_chosen;
};

} // namespace Smith::Tui
