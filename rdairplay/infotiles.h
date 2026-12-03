// infotiles.h
//
// Read-only information tiles for unattended (no live DJ) stations.
// Replaces the sound panel and live-operation controls.
//
//   This program is free software; you can redistribute it and/or modify
//   it under the terms of the GNU General Public License version 2 as
//   published by the Free Software Foundation.

#ifndef INFOTILES_H
#define INFOTILES_H

#include <QList>
#include <QPaintEvent>
#include <QJsonObject>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <rdlogplay.h>

class InfoTiles : public QWidget
{
 Q_OBJECT
 public:
  InfoTiles(RDLogPlay *log,QWidget *parent=0);
  QSize sizeHint() const;

 private slots:
  void playedData(int line);
  void tickData();

 protected:
  void paintEvent(QPaintEvent *e);

 private:
  void DrawTile(QPainter *p,const QRect &r,const QString &caption,
		const QStringList &lines,double fraction=-1.0,
		bool alert=false);
  static QString Clock(int msecs);
  void DrawStreamTile(QPainter *p,const QRect &r);
  void DrawRunway(QPainter *p,const QRect &r);
  QString Title(RDLogLine *ll) const;
  QString Describe(RDLogLine *ll) const;
  RDLogPlay *d_log;
  QTimer *d_timer;
  QStringList d_history;
  QString d_stream_status_file;
  bool d_stream_configured;
};

#endif  // INFOTILES_H
