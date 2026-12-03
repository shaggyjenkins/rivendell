// rdskin.cpp
//
// Application-wide look for the Rivendell GUI programs.
//
//   Copyright (C) 2026 shaggyjenkins
//
//   This program is free software; you can redistribute it and/or modify
//   it under the terms of the GNU General Public License version 2 as
//   published by the Free Software Foundation.
//

#include <stdlib.h>

#include <math.h>
#include <unistd.h>

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QPolygon>
#include <QProxyStyle>
#include <QStyleOptionViewItem>

#include "rd.h"
#include "rdprofile.h"
#include "rdskin.h"

//
// Rivendell's list models color their text per row (group colors and the
// like), and those colors were chosen for a light background.  Black text
// on a black list is not much use, so push a color toward readable when it
// does not have enough contrast with what it is drawn on.  Everything else
// is left exactly as the program asked for it.
//
static double Luminance(const QColor &c)
{
  double v[3]={c.redF(),c.greenF(),c.blueF()};
  for(int i=0;i<3;i++) {
    v[i]=(v[i]<=0.03928)?v[i]/12.92:pow((v[i]+0.055)/1.055,2.4);
  }
  return 0.2126*v[0]+0.7152*v[1]+0.0722*v[2];
}


static double Contrast(const QColor &a,const QColor &b)
{
  double la=Luminance(a);
  double lb=Luminance(b);
  if(la<lb) {
    double t=la;
    la=lb;
    lb=t;
  }
  return (la+0.05)/(lb+0.05);
}


static QColor Readable(const QColor &fg,const QColor &bg)
{
  if(Contrast(fg,bg)>=4.0) {
    return fg;
  }
  QColor target=(Luminance(bg)<0.4)?QColor(0xf0,0xf0,0xf0):QColor(0x10,0x10,0x10);
  QColor ret=fg;
  for(int i=0;(i<12)&&(Contrast(ret,bg)<4.5);i++) {
    ret=QColor((ret.red()*8+target.red()*2)/10,
	       (ret.green()*8+target.green()*2)/10,
	       (ret.blue()*8+target.blue()*2)/10);
  }
  return ret;
}


class RDSkinStyle : public QProxyStyle
{
 public:
  RDSkinStyle() : QProxyStyle("fusion") {}

  void drawControl(ControlElement element,const QStyleOption *option,
		   QPainter *painter,const QWidget *widget) const
  {
    const QStyleOptionViewItem *vo=
      qstyleoption_cast<const QStyleOptionViewItem *>(option);
    if((element==CE_ItemViewItem)&&(vo!=NULL)&&
       ((vo->state&State_Selected)==0)) {
      QStyleOptionViewItem o(*vo);
      QColor bg=o.palette.color(QPalette::Base);
      if(o.backgroundBrush.style()!=Qt::NoBrush) {
	bg=o.backgroundBrush.color();
      }
      else {
	if((o.features&QStyleOptionViewItem::Alternate)!=0) {
	  bg=o.palette.color(QPalette::AlternateBase);
	}
      }
      o.palette.setColor(QPalette::Text,
			 Readable(o.palette.color(QPalette::Text),bg));
      QProxyStyle::drawControl(element,&o,painter,widget);
      return;
    }
    QProxyStyle::drawControl(element,option,painter,widget);
  }
};


QString RDSkin::theme()
{
  QString ret;

  //
  // The environment wins, so a theme can be tried without touching rd.conf
  //
  if(getenv("RD_SKIN")!=NULL) {
    ret=QString(getenv("RD_SKIN")).trimmed().toLower();
  }
  else {
    RDProfile *p=new RDProfile();
    p->setSource(RD_CONF_FILE);
    ret=p->stringValue("Skin","Theme","2001").trimmed().toLower();
    delete p;
  }
  if((ret!="2001")&&(ret!="2010")&&(ret!="none")) {
    ret="2001";
  }
  return ret;
}


bool RDSkin::unattended()
{
  //
  // Stations without live DJs.  rdairplay hides the live-operation
  // controls and shows information tiles instead.
  //
  static int state=-1;
  if(state<0) {
    if(getenv("RD_UNATTENDED")!=NULL) {
      state=(QString(getenv("RD_UNATTENDED")).trimmed()!="0")?1:0;
    }
    else {
      RDProfile *p=new RDProfile();
      p->setSource(RD_CONF_FILE);
      state=p->boolValue("AirPlay","Unattended",false)?1:0;
      delete p;
    }
  }
  return state==1;
}


QColor RDSkin::airWidgetBackground()
{
  //
  // The panels behind the log and the cart wall in rdairplay.  Light grey
  // in Rivendell's original look.
  //
  static QString t=theme();

  if(t=="2001") {
    return QColor(0x22,0x22,0x22);
  }
  if(t=="2010") {
    return QColor(0x12,0x20,0x36);
  }
  return QColor(0xd0,0xd0,0xd0);
}


QColor RDSkin::logLineBackground()
{
  static QString t=theme();

  if(t=="2001") {
    return QColor(0x1a,0x1a,0x1a);
  }
  if(t=="2010") {
    return QColor(0x0c,0x18,0x2a);
  }
  return QColor(Qt::white);
}


QColor RDSkin::emptyButtonColor()
{
  static QString t=theme();

  if(t=="2001") {
    return QColor(0x2e,0x2e,0x2e);
  }
  if(t=="2010") {
    return QColor(0x1d,0x2f,0x4a);
  }
  return QColor(Qt::lightGray);
}


QPalette RDSkin::palette(const QString &theme)
{
  //
  // Everything below is picked from the palette by the style sheet, so a
  // theme is nothing more than a set of colors.
  //
  QColor window,button,base,alt_base,text,dim,light,midlight,mid,dark,accent;

  if(theme=="2010") {
    window=QColor(0x0f,0x1a,0x2a);
    button=QColor(0x1d,0x2f,0x4a);
    base=QColor(0x07,0x0e,0x18);
    alt_base=QColor(0x0b,0x15,0x23);
    text=QColor(0xdb,0xe8,0xff);
    dim=QColor(0x6c,0x80,0x9e);
    light=QColor(0x4a,0x68,0x94);
    midlight=QColor(0x2a,0x40,0x62);
    mid=QColor(0x16,0x24,0x3a);
    dark=QColor(0x04,0x08,0x10);
    accent=QColor(0x2b,0x7d,0xe9);
  }
  else {
    window=QColor(0x1c,0x1c,0x1c);
    button=QColor(0x2e,0x2e,0x2e);
    base=QColor(0x0c,0x0c,0x0c);
    alt_base=QColor(0x14,0x14,0x14);
    text=QColor(0xe8,0xe8,0xe8);
    dim=QColor(0x80,0x80,0x80);
    light=QColor(0x62,0x62,0x62);
    midlight=QColor(0x40,0x40,0x40);
    mid=QColor(0x26,0x26,0x26);
    dark=QColor(0x08,0x08,0x08);
    accent=QColor(0xc4,0x14,0x14);
  }

  QPalette p;
  p.setColor(QPalette::Window,window);
  p.setColor(QPalette::WindowText,text);
  p.setColor(QPalette::Base,base);
  p.setColor(QPalette::AlternateBase,alt_base);
  p.setColor(QPalette::Text,text);
  p.setColor(QPalette::Button,button);
  p.setColor(QPalette::ButtonText,text);
  p.setColor(QPalette::BrightText,QColor(0xff,0xff,0xff));
  p.setColor(QPalette::Light,light);
  p.setColor(QPalette::Midlight,midlight);
  p.setColor(QPalette::Mid,mid);
  p.setColor(QPalette::Dark,dark);
  p.setColor(QPalette::Shadow,QColor(0x00,0x00,0x00));
  p.setColor(QPalette::Highlight,accent);
  p.setColor(QPalette::HighlightedText,QColor(0xff,0xff,0xff));
  p.setColor(QPalette::Link,accent.lighter(150));
  p.setColor(QPalette::ToolTipBase,QColor(0x00,0x00,0x00));
  p.setColor(QPalette::ToolTipText,text);

  p.setColor(QPalette::Disabled,QPalette::WindowText,dim);
  p.setColor(QPalette::Disabled,QPalette::Text,dim);
  p.setColor(QPalette::Disabled,QPalette::ButtonText,dim);
  p.setColor(QPalette::Disabled,QPalette::Highlight,midlight);

  return p;
}


//
// Style sheets can't draw an arrow of their own, so make a pair of small
// images in the user's cache directory and point the style sheet at them.
//
static QString MakeArrow(bool up,const QColor &color,const QString &tag)
{
  QString dir=QDir::tempPath()+QString::asprintf("/rdskin-%d",(int)getuid());
  QDir().mkpath(dir);
  QString path=dir+"/arrow-"+(up?"up-":"down-")+tag+".png";
  QImage img(9,5,QImage::Format_ARGB32);
  img.fill(Qt::transparent);
  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing,false);
  p.setPen(Qt::NoPen);
  p.setBrush(color);
  QPolygon poly;
  if(up) {
    poly << QPoint(0,4) << QPoint(8,4) << QPoint(4,0);
  }
  else {
    poly << QPoint(0,0) << QPoint(8,0) << QPoint(4,4);
  }
  p.drawPolygon(poly);
  p.end();
  img.save(path,"PNG");
  return path;
}


QString RDSkin::styleSheet(const QString &down_arrow,const QString &up_arrow)
{
  //
  // Beveled, NeXTSTEP-style chrome.  Raised things have a light top and
  // left edge and a dark bottom and right; sunken things are the reverse.
  //
  return QString(
    // Family only: sizes stay as each program has laid them out.
    "* {"
    "  font-family: \"Futura\", \"Jost\", \"Century Gothic\", \"URW Gothic\","
    "               \"Avant Garde\", sans-serif;"
    "}"

    // Raised buttons
    "QPushButton, QToolButton {"
    "  background-color: palette(button);"
    "  color: palette(button-text);"
    "  border: 2px solid;"
    "  border-color: palette(light) palette(shadow) palette(shadow) palette(light);"
    "  padding: 2px 8px;"
    "}"
    "QPushButton:hover, QToolButton:hover {"
    "  background-color: palette(midlight);"
    "}"
    "QPushButton:pressed, QPushButton:checked, QToolButton:pressed,"
    "QToolButton:checked {"
    "  background-color: palette(dark);"
    "  border-color: palette(shadow) palette(light) palette(light) palette(shadow);"
    "}"
    "QPushButton:default {"
    "  border-color: palette(highlight) palette(shadow) palette(shadow) palette(highlight);"
    "}"
    "QPushButton:disabled, QToolButton:disabled {"
    "  color: palette(light);"
    "}"

    // Sunken wells
    "QLineEdit, QTextEdit, QPlainTextEdit, QSpinBox, QDoubleSpinBox,"
    "QDateEdit, QTimeEdit, QDateTimeEdit, QComboBox {"
    "  background-color: palette(base);"
    "  color: palette(text);"
    "  border: 2px solid;"
    "  border-color: palette(shadow) palette(light) palette(light) palette(shadow);"
    "  padding: 1px 3px;"
    "}"
    "QComboBox QAbstractItemView {"
    "  background-color: palette(base);"
    "  color: palette(text);"
    "  border: 1px solid palette(light);"
    "}"
    "QComboBox::drop-down {"
    "  border-left: 1px solid palette(shadow);"
    "  width: 16px;"
    "}"
    "QComboBox::down-arrow, QSpinBox::down-arrow, QDoubleSpinBox::down-arrow,"
    "QTimeEdit::down-arrow, QDateEdit::down-arrow {"
    "  image: url(%1); width: 9px; height: 5px;"
    "}"
    "QSpinBox::up-arrow, QDoubleSpinBox::up-arrow, QTimeEdit::up-arrow,"
    "QDateEdit::up-arrow {"
    "  image: url(%2); width: 9px; height: 5px;"
    "}"

    // Lists and tables
    "QTableView, QTreeView, QListView, QListWidget, QTableWidget {"
    "  background-color: palette(base);"
    "  alternate-background-color: palette(alternate-base);"
    "  color: palette(text);"
    "  gridline-color: palette(mid);"
    "  border: 2px solid;"
    "  border-color: palette(shadow) palette(light) palette(light) palette(shadow);"
    "}"
    "QHeaderView::section {"
    "  background-color: palette(button);"
    "  color: palette(button-text);"
    "  border: 1px solid;"
    "  border-color: palette(light) palette(shadow) palette(shadow) palette(light);"
    "  padding: 2px 4px;"
    "}"

    // Tabs: the selected one gets the accent along its top edge
    "QTabWidget::pane {"
    "  border: 2px solid;"
    "  border-color: palette(light) palette(shadow) palette(shadow) palette(light);"
    "  background-color: palette(window);"
    "}"
    "QTabBar::tab {"
    "  background-color: palette(mid);"
    "  color: palette(light);"
    "  border: 2px solid;"
    "  border-color: palette(light) palette(shadow) palette(shadow) palette(light);"
    "  padding: 3px 12px;"
    "  margin-right: 2px;"
    "}"
    "QTabBar::tab:selected {"
    "  background-color: palette(button);"
    "  color: palette(button-text);"
    "  border-top: 3px solid palette(highlight);"
    "}"

    // Scroll bars: square, beveled, no arrows
    "QScrollBar:vertical { background: palette(dark); width: 16px; margin: 0; }"
    "QScrollBar:horizontal { background: palette(dark); height: 16px; margin: 0; }"
    "QScrollBar::handle {"
    "  background: palette(button);"
    "  border: 2px solid;"
    "  border-color: palette(light) palette(shadow) palette(shadow) palette(light);"
    "  min-height: 24px; min-width: 24px;"
    "}"
    "QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }"
    "QScrollBar::add-page, QScrollBar::sub-page { background: palette(dark); }"

    // Sliders and meters
    "QSlider::groove:horizontal {"
    "  height: 6px; background: palette(dark);"
    "  border: 1px solid palette(shadow);"
    "}"
    "QSlider::groove:vertical {"
    "  width: 6px; background: palette(dark);"
    "  border: 1px solid palette(shadow);"
    "}"
    "QSlider::handle {"
    "  background: palette(button);"
    "  border: 2px solid;"
    "  border-color: palette(light) palette(shadow) palette(shadow) palette(light);"
    "  width: 14px; height: 14px; margin: -6px;"
    "}"
    "QProgressBar {"
    "  background: palette(dark);"
    "  border: 2px solid;"
    "  border-color: palette(shadow) palette(light) palette(light) palette(shadow);"
    "  color: palette(text); text-align: center;"
    "}"
    "QProgressBar::chunk { background: palette(highlight); }"

    // Boxes, menus, tips
    "QGroupBox {"
    "  border: 1px solid palette(light);"
    "  margin-top: 8px;"
    "}"
    "QGroupBox::title {"
    "  subcontrol-origin: margin; left: 8px; padding: 0 4px;"
    "  color: palette(text);"
    "}"
    "QMenuBar { background: palette(window); color: palette(text); }"
    "QMenuBar::item:selected { background: palette(highlight); }"
    "QMenu {"
    "  background: palette(window); color: palette(text);"
    "  border: 2px solid;"
    "  border-color: palette(light) palette(shadow) palette(shadow) palette(light);"
    "}"
    "QMenu::item:selected { background: palette(highlight); color: #ffffff; }"
    "QToolTip {"
    "  background: #000000; color: palette(text);"
    "  border: 1px solid palette(highlight); padding: 2px;"
    "}"
  ).arg(down_arrow).arg(up_arrow);
}


void RDSkin::apply()
{
  QString t=theme();

  if(t=="none") {
    QApplication::setStyle(RD_GUI_STYLE);
    return;
  }

  //
  // Fusion draws everything the style sheet doesn't claim from the
  // palette, so the two stay consistent.
  //
  QApplication::setStyle(new RDSkinStyle());
  QPalette p=palette(t);
  QApplication::setPalette(p);
  QColor ac=p.color(QPalette::Text);
  qApp->setStyleSheet(styleSheet(MakeArrow(false,ac,t),MakeArrow(true,ac,t)));
}


QColor RDSkin::autoModeColor()
{
  //
  // The "Automatic" operating mode box.  Bright green in the stock look;
  // a quiet panel grey/blue in the AIMS themes.
  //
  static QString t=theme();

  if(t=="2001") {
    return QColor(0x3a,0x3a,0x3d);
  }
  if(t=="2010") {
    return QColor(0x1c,0x34,0x5a);
  }
  return QColor(Qt::green);
}


QColor RDSkin::modeTextColor()
{
  static QString t=theme();

  if((t=="2001")||(t=="2010")) {
    return QColor(0xf2,0xf2,0xf2);
  }
  return QColor(Qt::black);
}
