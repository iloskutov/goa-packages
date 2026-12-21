/*
 * \brief  EDID of the virtio-gpu display: one mode at a refresh rate
 * \author Ivan Loskutov
 * \date   2026-12-21
 *
 * The guest's virtio-gpu driver takes only the modes of an EDID if the
 * device offers one, else it makes up modes of 60 Hz. An EDID with the one
 * detailed timing of the display's size at 'refresh_hz' makes the guest's
 * compositors and Android run at that rate. The blanking is the one of
 * CVT reduced blanking (160 pixels, 3 + 6 lines + back porch to 460 us),
 * whose pixel clock stays far below the 655 MHz of the EDID's field.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _EDID_H_
#define _EDID_H_

#include <stdint.h>

namespace Edid {

	enum { SIZE = 128 };

	struct Timing
	{
		unsigned width, height, refresh_hz;

		unsigned h_front = 48, h_sync = 32, h_back = 80;
		unsigned v_front = 3,  v_sync = 6;

		unsigned h_total() const { return width + h_front + h_sync + h_back; }

		/* the vertical blanking of CVT-RB: at least 460 us, 3 + 6 + 6 lines */
		unsigned v_blank() const
		{
			uint64_t const frame_ns = 1000000000ull / refresh_hz;
			uint64_t const line_ns  = frame_ns / (height + 3 + 6 + 6);
			unsigned lines = unsigned((460000 + line_ns - 1) / line_ns);
			return lines < 15 ? 15 : lines;
		}

		unsigned v_total() const { return height + v_blank(); }

		/* the pixel clock in units of 10 kHz */
		unsigned clock_10khz() const {
			return unsigned((uint64_t)h_total() * v_total() * refresh_hz / 10000); }

		bool valid() const
		{
			return width && height && width < 4096 && height < 4096
			    && refresh_hz && refresh_hz <= 240 && clock_10khz() <= 0xffff
			    && clock_10khz() > 0;
		}
	};

	/* the 18 bytes of a detailed timing descriptor */
	inline void detailed_timing(uint8_t *d, Timing const &t)
	{
		unsigned const clock   = t.clock_10khz();
		unsigned const h_blank = t.h_front + t.h_sync + t.h_back;
		unsigned const v_blank = t.v_blank();

		d[0]  = uint8_t(clock & 0xff);
		d[1]  = uint8_t(clock >> 8);
		d[2]  = uint8_t(t.width & 0xff);
		d[3]  = uint8_t(h_blank & 0xff);
		d[4]  = uint8_t(((t.width >> 8) << 4) | (h_blank >> 8));
		d[5]  = uint8_t(t.height & 0xff);
		d[6]  = uint8_t(v_blank & 0xff);
		d[7]  = uint8_t(((t.height >> 8) << 4) | (v_blank >> 8));
		d[8]  = uint8_t(t.h_front & 0xff);
		d[9]  = uint8_t(t.h_sync & 0xff);
		d[10] = uint8_t(((t.v_front & 0xf) << 4) | (t.v_sync & 0xf));
		d[11] = uint8_t(((t.h_front >> 8) << 6) | ((t.h_sync >> 8) << 4)
		              | ((t.v_front >> 4) << 2) | (t.v_sync >> 4));
		d[12] = d[13] = d[14] = 0;   /* image size unknown */
		d[15] = d[16] = 0;           /* no border */
		d[17] = 0x1e;                /* digital separate sync, +hsync +vsync */
	}

	/* a display descriptor with a text: 0xfc the name */
	inline void text_descriptor(uint8_t *d, uint8_t tag, char const *text)
	{
		d[0] = d[1] = d[2] = 0; d[3] = tag; d[4] = 0;
		unsigned i = 0;
		for (; i < 13 && text[i]; i++) d[5 + i] = uint8_t(text[i]);
		if (i < 13) d[5 + i++] = '\n';
		for (; i < 13; i++) d[5 + i] = ' ';
	}

	inline void dummy_descriptor(uint8_t *d)
	{
		for (unsigned i = 0; i < 18; i++) d[i] = 0;
		d[3] = 0x10;
	}

	/* EDID 1.4 base block with 't' as preferred and only timing */
	inline void generate(uint8_t *e, Timing const &t)
	{
		for (unsigned i = 0; i < SIZE; i++) e[i] = 0;

		uint8_t const header[] { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
		for (unsigned i = 0; i < 8; i++) e[i] = header[i];

		/* manufacturer "GVM", not in the PNP registry: 3 letters of 5 bits */
		uint16_t const id = uint16_t((('G' - '@') << 10) | (('V' - '@') << 5) | ('M' - '@'));
		e[8]  = uint8_t(id >> 8);
		e[9]  = uint8_t(id & 0xff);
		e[10] = 1;                    /* product */
		e[16] = 0;                    /* week unknown */
		e[17] = 2026 - 1990;          /* year */
		e[18] = 1; e[19] = 4;         /* EDID 1.4 */
		e[20] = 0x80;                 /* digital input */
		e[23] = 120;                  /* gamma 2.2 */
		e[24] = 0x02;                 /* preferred timing in the first descriptor */

		/* chromaticity of sRGB */
		uint8_t const chroma[] { 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54 };
		for (unsigned i = 0; i < 10; i++) e[25 + i] = chroma[i];

		/* no standard timings */
		for (unsigned i = 38; i < 54; i++) e[i] = 0x01;

		detailed_timing (&e[54], t);
		text_descriptor (&e[72], 0xfc, "Genode VMM");
		dummy_descriptor(&e[90]);
		dummy_descriptor(&e[108]);

		uint8_t sum = 0;
		for (unsigned i = 0; i < SIZE - 1; i++) sum = uint8_t(sum + e[i]);
		e[SIZE - 1] = uint8_t(0x100 - sum);
	}
}

#endif /* _EDID_H_ */
