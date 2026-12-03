// infotiles.cpp
//
// Read-only information tiles for unattended (no live DJ) stations.
//
//   This program is free software; you can redistribute it and/or modify
//   it under the terms of the GNU General Public License version 2 as
//   published by the Free Software Foundation.

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QJsonDocument>
#include <QPainter>
#include <QPalette>
#include <QTime>

#include <rdprofile.h>
#include <rdconf.h>

#include "infotiles.h"

#define INFOTILES_HISTORY_SIZE 6

InfoTiles::InfoTiles(RDLogPlay *log,QWidget *parent)
  : QWidget(parent)
{
  d_log=log;
  RDProfile *p=new RDProfile();
  p->setSource(RD_CONF_FILE);
  d_stream_configured=!p->stringValue("Streamer","Host","").isEmpty();
  d_stream_status_file=
    p->stringValue("Streamer","StatusFile","/run/rdstreamd/status.json");
  delete p;
  connect(d_log,SIGNAL(played(int)),this,SLOT(playedData(int)));
  d_timer=new QTimer(this);
  connect(d_timer,SIGNAL(timeout()),this,SLOT(tickData()));
  d_timer->start(500);
}


QSize InfoTiles::sizeHint() const
{
  return QSize(700,500);
}


void InfoTiles::playedData(int line)
{
  RDLogLine *ll=d_log->logLine(line);
  if(ll==NULL) {
    return;
  }
  d_history.prepend(QTime::currentTime().toString("hh:mm")+"  "+Describe(ll));
  while(d_history.size()>INFOTILES_HISTORY_SIZE) {
    d_history.removeLast();
  }
}


void InfoTiles::tickData()
{
  update();
}


QString InfoTiles::Clock(int msecs)
{
  if(msecs<0) {
    msecs=0;
  }
  int s=(msecs+500)/1000;
  return QString::asprintf("%d:%02d",s/60,s%60);
}


QString InfoTiles::Title(RDLogLine *ll) const
{
  QString ret=ll->title().trimmed();
  if(ret.isEmpty()) {
    ret=QString::asprintf("Cart %06u",ll->cartNumber());
  }
  return ret;
}


QString InfoTiles::Describe(RDLogLine *ll) const
{
  if(ll==NULL) {
    return QString();
  }
  QString ret=ll->title();
  if(!ll->artist().isEmpty()) {
    ret=ll->artist()+" - "+ret;
  }
  if(ret.trimmed().isEmpty()) {
    ret=QString::asprintf("Cart %06u",ll->cartNumber());
  }
  return ret;
}


void InfoTiles::DrawTile(QPainter *p,const QRect &r,const QString &caption,
			 const QStringList &lines,double fraction,bool alert)
{
  QPalette pal=palette();
  QColor accent=pal.color(QPalette::Highlight);
  QColor fg=pal.color(QPalette::Text);
  QColor dim=fg.darker(170);

  //
  // Body and NeXT-style bevel
  //
  p->fillRect(r,pal.color(QPalette::Button).darker(120));
  p->setPen(pal.color(QPalette::Light));
  p->drawLine(r.left(),r.top(),r.right(),r.top());
  p->drawLine(r.left(),r.top(),r.left(),r.bottom());
  p->setPen(pal.color(QPalette::Dark));
  p->drawLine(r.left(),r.bottom(),r.right(),r.bottom());
  p->drawLine(r.right(),r.top(),r.right(),r.bottom());

  //
  // Accent edge
  //
  p->fillRect(QRect(r.left()+1,r.top()+1,4,r.height()-2),
	      alert?QColor(0xff,0x40,0x40):accent);

  //
  // Caption
  //
  QFont cf=font();
  cf.setPixelSize(13);
  cf.setCapitalization(QFont::AllUppercase);
  cf.setLetterSpacing(QFont::AbsoluteSpacing,2);
  p->setFont(cf);
  p->setPen(dim);
  p->drawText(r.left()+16,r.top()+8,r.width()-24,20,
	      Qt::AlignLeft|Qt::AlignVCenter,caption);

  //
  // Body text.  First line is large, the rest are secondary.
  //
  int y=r.top()+34;
  for(int i=0;i<lines.size();i++) {
    QFont f=font();
    f.setPixelSize(i==0?26:17);
    p->setFont(f);
    p->setPen(i==0?fg:dim);
    QFontMetrics fm(f);
    QString t=fm.elidedText(lines.at(i),Qt::ElideRight,r.width()-28);
    p->drawText(r.left()+16,y,r.width()-28,fm.height()+4,
		Qt::AlignLeft|Qt::AlignVCenter,t);
    y+=fm.height()+(i==0?8:4);
  }

  //
  // Progress bar
  //
  if(fraction>=0.0) {
    QRect b(r.left()+16,r.bottom()-18,r.width()-32,8);
    p->fillRect(b,pal.color(QPalette::Base));
    p->fillRect(QRect(b.left(),b.top(),(int)(b.width()*fraction),b.height()),
		accent);
  }
}


void InfoTiles::paintEvent(QPaintEvent *e)
{
  QPainter p(this);
  p.setRenderHint(QPainter::TextAntialiasing);
  p.fillRect(rect(),palette().color(QPalette::Window));

  const int gap=8;
  int runway_w=0;
  if(width()>=760) {
    runway_w=262;
    DrawRunway(&p,QRect(gap,gap,runway_w-gap,height()-2*gap));
    p.translate(runway_w,0);
  }
  const int W=width()-runway_w;
  int w=(W-3*gap)/2;
  int w3=(W-4*gap)/3;
  int hh=(height()-4*gap)/3;
  QRect now(gap,gap,W-2*gap,hh);
  QRect next(gap,2*gap+hh,w,hh);
  QRect timed(2*gap+w,2*gap+hh,W-(2*gap+w)-gap,hh);
  QRect status(gap,3*gap+2*hh,w3,hh);
  QRect stream(2*gap+w3,3*gap+2*hh,w3,hh);
  QRect last(3*gap+2*w3,3*gap+2*hh,W-(3*gap+2*w3)-gap,hh);

  //
  // Now Playing
  //
  int lines[TRANSPORT_QUANTITY];
  int n=d_log->runningEvents(lines,false);
  QStringList l;
  double frac=-1.0;
  bool idle=true;
  if(n>0) {
    RDLogLine *ll=d_log->logLine(lines[0]);
    if(ll!=NULL) {
      idle=false;
      l.push_back(Title(ll));
      if(!ll->artist().isEmpty()) {
	l.push_back(ll->artist());
      }
      int len=ll->effectiveLength();
      int pos=ll->playPosition();
      l.push_back(QString::asprintf("Cart %06u    %s / %s    -%s",
				    ll->cartNumber(),
				    Clock(pos).toUtf8().constData(),
				    Clock(len).toUtf8().constData(),
				    Clock(len-pos).toUtf8().constData()));
      if(len>0) {
	frac=(double)pos/(double)len;
	if(frac>1.0) {
	  frac=1.0;
	}
      }
    }
  }
  if(idle) {
    l.push_back(tr("Nothing playing"));
  }
  DrawTile(&p,now,tr("Now Playing"),l,frac,idle);

  //
  // Next Up
  //
  l.clear();
  int line=d_log->nextLine();
  for(int i=0;(i<3)&&(line>=0);i++) {
    RDLogLine *ll=d_log->logLine(line);
    if(ll==NULL) {
      break;
    }
    if(i==0) {
      l.push_back(Title(ll));
      if(!ll->artist().isEmpty()) {
	l.push_back(ll->artist());
      }
    }
    else {
      l.push_back(Describe(ll));
    }
    line=d_log->nextLine(line);
  }
  if(l.isEmpty()) {
    l.push_back(tr("End of log"));
  }
  DrawTile(&p,next,tr("Next Up"),l,-1.0,l.at(0)==tr("End of log"));

  //
  // Next Timed Event
  //
  l.clear();
  QTime nowt=QTime::currentTime();
  for(int i=(d_log->nextLine()<0)?d_log->lineCount():d_log->nextLine();
      i<d_log->lineCount();i++) {
    RDLogLine *ll=d_log->logLine(i);
    if((ll!=NULL)&&(ll->timeType()==RDLogLine::Hard)&&
       (ll->startTime(RDLogLine::Logged).isValid())) {
      int secs=nowt.secsTo(ll->startTime(RDLogLine::Logged));
      l.push_back(ll->startTime(RDLogLine::Logged).toString("h:mm:ss ap"));
      l.push_back(Title(ll));
      if(!ll->artist().isEmpty()) {
	l.push_back(ll->artist());
      }
      if(secs>=0) {
	l.push_back(tr("in")+" "+Clock(secs*1000));
      }
      break;
    }
  }
  if(l.isEmpty()) {
    l.push_back(tr("None scheduled"));
  }
  DrawTile(&p,timed,tr("Next Timed Event"),l);

  //
  // Log Status
  //
  l.clear();
  QString name=d_log->logName();
  l.push_back(name.isEmpty()?tr("No log loaded"):name);
  l.push_back(tr("Service")+": "+d_log->serviceName());
  l.push_back(QString::number(d_log->lineCount())+" "+tr("events"));
  if(d_log->nextStop().isValid()) {
    l.push_back(tr("Next stop")+": "+d_log->nextStop().toString("h:mm:ss ap"));
  }
  DrawTile(&p,status,tr("Log Status"),l,-1.0,name.isEmpty());

  //
  // Stream Health
  //
  DrawStreamTile(&p,stream);

  //
  // Last Played
  //
  l=d_history;
  if(l.isEmpty()) {
    l.push_back(tr("Nothing yet"));
  }
  DrawTile(&p,last,tr("Last Played"),l);
}


void InfoTiles::DrawStreamTile(QPainter *p,const QRect &r)
{
  QStringList l;
  bool alert=false;
  if(!d_stream_configured) {
    DrawTile(p,r,tr("Stream Health"),QStringList()<<tr("Not configured"));
    return;
  }
  QFileInfo fi(d_stream_status_file);
  QFile f(d_stream_status_file);
  QJsonObject o;
  if(f.open(QIODevice::ReadOnly)) {
    o=QJsonDocument::fromJson(f.readAll()).object();
    f.close();
  }
  qint64 age=o.isEmpty()?-1:
    (QDateTime::currentSecsSinceEpoch()-(qint64)o.value("time").toDouble());
  if(o.isEmpty()||(age>6)) {
    l.push_back(tr("Stream down"));
    l.push_back(o.isEmpty()?tr("No status file"):
		tr("Last report")+" "+QString::number(age)+" s "+tr("ago"));
    DrawTile(p,r,tr("Stream Health"),l,-1.0,true);
    return;
  }
  QString state=o.value("state").toString();
  if(state=="streaming") {
    qint64 up=(qint64)o.value("uptime").toDouble();
    l.push_back(tr("Streaming"));
    l.push_back(QString::number(o.value("bitrate").toInt())+" kbps    "+
		QString::asprintf("%lld:%02lld:%02lld",up/3600,(up/60)%60,
				  up%60));
    QString sent=o.value("title").toString();
    if(!sent.isEmpty()) {
      l.push_back(tr("Title")+": "+sent);
    }
    if(!o.value("pad_connected").toBool()) {
      l.push_back(tr("No now-playing feed"));
      alert=true;
    }
    if(!o.value("jack_connected").toBool()) {
      l.push_back(tr("No audio from Rivendell"));
      alert=true;
    }
    if(o.value("dropped_frames").toDouble()>0.0) {
      l.push_back(QString::number((qint64)o.value("dropped_frames").toDouble())+
		  " "+tr("frames dropped"));
    }
  }
  else {
    alert=true;
    l.push_back(state=="connecting"?tr("Connecting"):tr("Starting"));
    QString msg=o.value("message").toString();
    if(!msg.isEmpty()) {
      l.push_back(msg);
    }
  }
  if(o.value("reconnects").toInt()>0) {
    l.push_back(QString::number(o.value("reconnects").toInt())+" "+
		tr("reconnects"));
  }
  DrawTile(p,r,tr("Stream Health"),l,-1.0,alert);
}


void InfoTiles::DrawRunway(QPainter *p,const QRect &r)
{
  //
  // Log Runway: what is coming, with the clock time each event should
  // start, so a glance shows whether the log will make the next hard time.
  //
  p->save();
  QColor bg=palette().color(QPalette::Base);
  QColor fg=palette().color(QPalette::Text);
  QColor dim=fg;
  dim.setAlpha(170);
  p->fillRect(r,bg);
  p->setPen(QPen(palette().color(QPalette::Mid),1));
  p->drawRect(r.adjusted(0,0,-1,-1));

  QFont cap=font();
  cap.setPixelSize(13);
  p->setFont(cap);
  p->setPen(dim);
  p->drawText(QRect(r.x()+12,r.y()+4,r.width()-24,24),
	      Qt::AlignVCenter|Qt::AlignLeft,tr("LOG RUNWAY"));
  p->drawLine(r.x(),r.y()+30,r.right(),r.y()+30);

  QFont f1=font();
  f1.setPixelSize(15);
  QFont f2=font();
  f2.setPixelSize(12);
  QTime t=QTime::currentTime();
  int y=r.y()+34;
  int rowh=44;
  int line=d_log->nextLine();
  QTime hard;
  int count=0;
  for(;(line>=0)&&(line<d_log->lineCount())&&(y+rowh<r.bottom()-26);
      line=d_log->nextLine(line)) {
    RDLogLine *ll=d_log->logLine(line);
    if(ll==NULL) {
      break;
    }
    QTime st=t;
    if(ll->timeType()==RDLogLine::Hard) {
      st=ll->startTime(RDLogLine::Logged);
      if(hard.isNull()||(!hard.isValid())) {
	hard=st;
      }
    }
    else {
      st=t;
    }
    p->setPen(dim);
    p->setFont(f2);
    p->drawText(QRect(r.x()+12,y,52,rowh),Qt::AlignVCenter|Qt::AlignLeft,
		st.toString("h:mm"));
    p->setPen(fg);
    p->setFont(f1);
    QFontMetrics fm(f1);
    int tw=r.width()-82;
    p->drawText(QRect(r.x()+66,y+4,tw,20),Qt::AlignVCenter|Qt::AlignLeft,
		fm.elidedText(Title(ll),Qt::ElideRight,tw));
    p->setPen(dim);
    p->setFont(f2);
    QFontMetrics fm2(f2);
    p->drawText(QRect(r.x()+66,y+23,tw,16),Qt::AlignVCenter|Qt::AlignLeft,
		fm2.elidedText(ll->artist(),Qt::ElideRight,tw));
    p->setPen(QPen(palette().color(QPalette::Mid),1));
    p->drawLine(r.x(),y+rowh-1,r.right(),y+rowh-1);
    if(ll->effectiveLength()>0) {
      t=t.addMSecs(ll->effectiveLength());
    }
    y+=rowh;
    count++;
  }
  if(count==0) {
    p->setPen(dim);
    p->setFont(f1);
    p->drawText(QRect(r.x()+12,y,r.width()-24,30),Qt::AlignVCenter,
		tr("End of log"));
  }
  if(hard.isValid()) {
    int secs=QTime::currentTime().secsTo(hard);
    if(secs>=0) {
      p->setPen(dim);
      p->setFont(f2);
      p->drawText(QRect(r.x()+12,r.bottom()-24,r.width()-24,20),
		  Qt::AlignVCenter,
		  tr("Next hard time in")+" "+Clock(secs*1000));
    }
  }
  p->restore();
}
