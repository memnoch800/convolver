PFFFT (Julien Pommier), https://bitbucket.org/jpommier/pffft - pffft.c / pffft.h
fetched 2026-12-15. FFTPACK-derived licence: see LICENSE.txt (its notice must
ship with binaries; packaging/make_zip.sh puts it in LICENSES.txt).

Local patch (marked "k-space convolver patch"): pffft_setup_bytes() and
pffft_init_setup() build the setup in caller-owned memory, and
PFFFT_NO_MALLOC leaves malloc out, so core/ needs no allocation after init.
