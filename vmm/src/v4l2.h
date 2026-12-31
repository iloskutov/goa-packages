/*
 * \brief  Structures of the V4L2 and virtio-media protocols
 * \author Ivan Loskutov
 * \date   2026-12-28
 *
 * The payloads of virtio-media are the 64-bit structures of V4L2
 * (linux/videodev2.h). Host test of their layout: test/test_v4l2.cc.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _V4L2_H_
#define _V4L2_H_

#include <stdint.h>

namespace V4l2 {

	constexpr uint32_t fourcc(char const (&s)[5]) {
		return uint32_t(s[0]) | uint32_t(s[1]) << 8 | uint32_t(s[2]) << 16 | uint32_t(s[3]) << 24; }

	enum : uint32_t {
		CAP_VIDEO_M2M_MPLANE = 0x4000,
		CAP_EXT_PIX_FORMAT   = 0x200000,
		CAP_STREAMING        = 0x4000000,
	};

	/* codes of the ioctls */
	enum : uint32_t {
		ENUM_FMT = 2, G_FMT = 4, S_FMT = 5, REQBUFS = 8, QUERYBUF = 9, QBUF = 15,
		STREAMON = 18, STREAMOFF = 19, G_CTRL = 27, TRY_FMT = 64, G_EXT_CTRLS = 71,
		ENUM_FRAMESIZES = 74, SUBSCRIBE_EVENT = 90, UNSUBSCRIBE_EVENT = 91,
		G_SELECTION = 94, S_SELECTION = 95, DECODER_CMD = 96, TRY_DECODER_CMD = 97,
	};

	enum Buf_type : uint32_t {
		TYPE_CAPTURE = 1, TYPE_CAPTURE_MPLANE = 9, TYPE_OUTPUT_MPLANE = 10 };

	enum : uint32_t { MEMORY_MMAP = 1, MEMORY_DMABUF = 4 };

	enum : uint32_t { FIELD_NONE = 1 };

	enum : uint32_t { FMT_FLAG_COMPRESSED = 1, FRMSIZE_STEPWISE = 3 };

	enum : uint32_t { BUF_CAP_MMAP = 1, BUF_CAP_DMABUF = 4, BUF_CAP_ORPHANED = 0x10 };

	enum : uint32_t {
		BUF_FLAG_QUEUED = 0x2, BUF_FLAG_ERROR = 0x40, BUF_FLAG_TIMESTAMP_COPY = 0x4000,
		BUF_FLAG_LAST = 0x100000 };

	enum : uint32_t { CID_MIN_BUFFERS_FOR_CAPTURE = 0x980927 };

	enum : uint32_t { EVENT_ALL = 0, EVENT_EOS = 2, EVENT_SOURCE_CHANGE = 5 };

	enum : uint32_t { SRC_CH_RESOLUTION = 1 };

	enum : uint32_t { DEC_CMD_START = 0, DEC_CMD_STOP = 1 };

	enum : uint32_t {
		SEL_CROP = 0, SEL_CROP_BOUNDS = 2, SEL_COMPOSE = 0x100, SEL_COMPOSE_BOUNDS = 0x102 };

	enum { MAX_PLANES = 8 };

	struct Fmtdesc
	{
		uint32_t index, type, flags;
		uint8_t  description[32];
		uint32_t pixelformat, mbus_code, reserved[3];
	};

	struct Plane_format
	{
		uint32_t sizeimage, bytesperline;
		uint16_t reserved[6];
	};

	struct Format
	{
		uint32_t     type, pad;
		uint32_t     width, height, pixelformat, field, colorspace;
		Plane_format plane[MAX_PLANES];
		uint8_t      num_planes, flags, ycbcr_enc, quantization, xfer_func;
		uint8_t      reserved[7 + 8];
	};

	struct Requestbuffers
	{
		uint32_t count, type, memory, capabilities;
		uint8_t  flags, reserved[3];
	};

	struct Plane
	{
		uint32_t bytesused, length;
		union { uint32_t mem_offset; uint64_t m; };
		uint32_t data_offset, reserved[11];
	};

	struct Buffer
	{
		uint32_t index, type, bytesused, flags, field, pad;
		int64_t  tv_sec, tv_usec;
		uint32_t timecode[4];
		uint32_t sequence, memory;
		uint64_t m;
		uint32_t length, reserved2;
		int32_t  request_fd;
		uint32_t pad2;
	};

	struct Frmsizeenum
	{
		uint32_t index, pixel_format, type;
		uint32_t min_width, max_width, step_width, min_height, max_height, step_height;
		uint32_t reserved[2];
	};

	struct Event_subscription { uint32_t type, id, flags, reserved[5]; };

	struct Event
	{
		uint32_t type, pad;
		union { uint32_t changes; uint64_t data[8]; };
		uint32_t pending, sequence;
		int64_t  tv_sec, tv_nsec;
		uint32_t id, reserved[8], pad2;
	};

	struct Decoder_cmd { uint32_t cmd, flags, data[16]; };

	struct Rect { int32_t left, top; uint32_t width, height; };

	struct Selection { uint32_t type, target, flags; Rect r; uint32_t reserved[9]; };

	struct Control { uint32_t id; int32_t value; };

	struct Ext_controls
	{
		uint32_t which, count, error_idx;
		int32_t  request_fd;
		uint32_t reserved, pad;
		uint64_t controls;
	};

	struct Ext_control
	{
		uint32_t id, size, reserved;
		int32_t  value;
		uint32_t value_high;
	};
}


namespace Virtio_media_protocol {

	enum : uint32_t { CMD_OPEN = 1, CMD_CLOSE, CMD_IOCTL, CMD_MMAP, CMD_MUNMAP };

	enum : uint32_t { EVT_ERROR = 0, EVT_DQBUF, EVT_EVENT };

	struct Command
	{
		uint32_t cmd, reserved;
		union {
			struct { uint32_t session_id; union { uint32_t code, flags; }; uint32_t offset; };
			uint64_t driver_addr;  /* CMD_MUNMAP */
		};
	};

	enum { CMD_IOCTL_SIZE = 16, CMD_MMAP_SIZE = 20, CMD_MUNMAP_SIZE = 16, CMD_CLOSE_SIZE = 16 };

	struct Response   { uint32_t status, reserved; };
	struct Open_resp  { Response hdr; uint32_t session_id, reserved; };
	struct Mmap_resp  { Response hdr; uint64_t driver_addr, len; };

	struct Event_header { uint32_t event, session_id; };

	struct Dqbuf_event
	{
		Event_header hdr;
		V4l2::Buffer buffer;
		V4l2::Plane  planes[V4l2::MAX_PLANES];
	};

	struct V4l2_event { Event_header hdr; V4l2::Event event; };
}

#endif /* _V4L2_H_ */
