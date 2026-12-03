// rdskin.h
//
// Application-wide look for the Rivendell GUI programs.
//
// Themes (selected with the RD_SKIN environment variable, or with
// Theme= in the [Skin] section of rd.conf):
//
//   2001  - HAL-9000 greys, blacks and whites.  Red is the only color.
//   2010  - the same chrome in the blue spectrum of SAL-9000.
//   none  - Rivendell's original look.
//
// The chrome is a dark, beveled, NeXTSTEP-flavored one.  The colors all
// come from the palette, so widgets that set a palette of their own (the
// colored cart buttons, for instance) keep their meaning.
//
//   Copyright (C) 2026 shaggyjenkins
//
//   This program is free software; you can redistribute it and/or modify
//   it under the terms of the GNU General Public License version 2 as
//   published by the Free Software Foundation.
//

#ifndef RDSKIN_H
#define RDSKIN_H

#include <QColor>
#include <QPalette>
#include <QString>

class RDSkin
{
 public:
  static void apply();
  static bool unattended();
  static QString theme();
  static QColor airWidgetBackground();
  static QColor logLineBackground();
  static QColor emptyButtonColor();
  static QColor autoModeColor();
  static QColor modeTextColor();
  static QPalette palette(const QString &theme);
  static QString styleSheet(const QString &down_arrow,
			    const QString &up_arrow);
};


#endif  // RDSKIN_H
