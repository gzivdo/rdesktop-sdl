/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RDESKTOP_BGR_H
#define RDESKTOP_BGR_H

#if (defined(__i386__) || defined(__x86_64__)) && defined(__GNUC__)
#include <tmmintrin.h>
#define HAVE_BGR_SSSE3 1
#endif

/* RDP BGR24 to native XRGB8888. A 16-pixel block consumes exactly
 * 48 bytes, including at the end of a tightly packed network buffer. */
static inline void
bgr_tail(uint32 *dst, const uint8 *src, int n)
{
	for (; n > 0; --n, src += 3)
		*dst++ = src[0] | (src[1] << 8) | (src[2] << 16);
}

#ifdef HAVE_BGR_SSSE3
__attribute__((target("ssse3")))
static void
bgr_ssse3(uint8 *out, int pitch, const uint8 *src, int stride, int w, int h)
{
	const __m128i mask = _mm_setr_epi8(0,1,2,-1, 3,4,5,-1, 6,7,8,-1, 9,10,11,-1);
	for (int y = 0; y < h; ++y)
	{
		const uint8 *p = src + y * stride;
		uint8 *d = out + y * pitch;
		int n = w;
		for (; n >= 16; n -= 16, p += 48, d += 64)
		{
			__m128i a = _mm_loadu_si128((const __m128i *) p);
			__m128i b = _mm_loadu_si128((const __m128i *) (p + 16));
			__m128i c = _mm_loadu_si128((const __m128i *) (p + 32));
			_mm_storeu_si128((__m128i *) d, _mm_shuffle_epi8(a, mask));
			_mm_storeu_si128((__m128i *) (d + 16), _mm_shuffle_epi8(_mm_alignr_epi8(b, a, 12), mask));
			_mm_storeu_si128((__m128i *) (d + 32), _mm_shuffle_epi8(_mm_alignr_epi8(c, b, 8), mask));
			_mm_storeu_si128((__m128i *) (d + 48), _mm_shuffle_epi8(_mm_srli_si128(c, 4), mask));
		}
		bgr_tail((uint32 *) d, p, n);
	}
}
#endif

/* The caller can walk the source bottom-up with a negative byte stride. */
static inline void
bgr_to_xrgb(uint8 *out, int pitch, const uint8 *src, int stride, int w, int h)
{
#ifdef HAVE_BGR_SSSE3
	if (w >= 16 && __builtin_cpu_supports("ssse3"))
	{
		bgr_ssse3(out, pitch, src, stride, w, h);
		return;
	}
#endif
	for (int y = 0; y < h; ++y)
		bgr_tail((uint32 *) (out + y * pitch), src + y * stride, w);
}
#endif
