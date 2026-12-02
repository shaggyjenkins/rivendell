## Makefile.am
##
## Automake.am for the Rivendell native Icecast streamer
##
##   This program is free software; you can redistribute it and/or modify
##   it under the terms of the GNU General Public License version 2 as
##   published by the Free Software Foundation.

AM_CPPFLAGS = -Wall -Wno-strict-aliasing -std=c++11 @LIBJACK_CFLAGS@ @LIBSHOUT_CFLAGS@

sbin_PROGRAMS = rdstreamd

dist_rdstreamd_SOURCES = rdstreamd.cpp

rdstreamd_LDADD = @LIBJACK_LIBS@ @LIBSHOUT_LIBS@ -lmp3lame -lpthread

EXTRA_DIST = rdstreamd.cpp

CLEANFILES = *~
DISTCLEANFILES = *~
MAINTAINERCLEANFILES = *~\
                       Makefile.in
