/*
 * \brief  Host test (64-bit Linux): the structures of src/v4l2.h have the
 *         layout of the kernel's
 * \author Ivan Loskutov
 * \date   2026-12-28
 *
 *   c++ -std=c++20 -Wno-enum-compare -Isrc -fsyntax-only test/test_v4l2.cc
 *
 * With -DVIRTIO_MEDIA and -I<virtio-media>/driver also those of virtio-media.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#include <cstddef>
#include <linux/videodev2.h>
#include <v4l2.h>

#define SIZE(a, b)         static_assert(sizeof(V4l2::a) == sizeof(b))
#define FIELD(a, x, b, y)  static_assert(offsetof(V4l2::a, x) == offsetof(b, y))
#define IOCTL(a)           static_assert(V4l2::a == _IOC_NR(VIDIOC_##a))
#define VALUE(a)           static_assert(V4l2::a == V4L2_##a)

SIZE(Fmtdesc, v4l2_fmtdesc);
FIELD(Fmtdesc, pixelformat, v4l2_fmtdesc, pixelformat);

SIZE(Format, v4l2_format);
SIZE(Plane_format, v4l2_plane_pix_format);
FIELD(Format, width,        v4l2_format, fmt.pix_mp.width);
FIELD(Format, colorspace,   v4l2_format, fmt.pix_mp.colorspace);
FIELD(Format, plane,        v4l2_format, fmt.pix_mp.plane_fmt);
FIELD(Format, num_planes,   v4l2_format, fmt.pix_mp.num_planes);
FIELD(Format, ycbcr_enc,    v4l2_format, fmt.pix_mp.ycbcr_enc);
FIELD(Format, quantization, v4l2_format, fmt.pix_mp.quantization);
FIELD(Format, xfer_func,    v4l2_format, fmt.pix_mp.xfer_func);

SIZE(Requestbuffers, v4l2_requestbuffers);
FIELD(Requestbuffers, capabilities, v4l2_requestbuffers, capabilities);

SIZE(Plane, v4l2_plane);
FIELD(Plane, m,           v4l2_plane, m);
FIELD(Plane, data_offset, v4l2_plane, data_offset);

SIZE(Buffer, v4l2_buffer);
FIELD(Buffer, field,      v4l2_buffer, field);
FIELD(Buffer, tv_sec,     v4l2_buffer, timestamp);
FIELD(Buffer, sequence,   v4l2_buffer, sequence);
FIELD(Buffer, memory,     v4l2_buffer, memory);
FIELD(Buffer, m,          v4l2_buffer, m);
FIELD(Buffer, length,     v4l2_buffer, length);
FIELD(Buffer, request_fd, v4l2_buffer, request_fd);

SIZE(Frmsizeenum, v4l2_frmsizeenum);
FIELD(Frmsizeenum, min_width,   v4l2_frmsizeenum, stepwise.min_width);
FIELD(Frmsizeenum, step_height, v4l2_frmsizeenum, stepwise.step_height);

SIZE(Event_subscription, v4l2_event_subscription);
SIZE(Event, v4l2_event);
FIELD(Event, changes, v4l2_event, u.src_change.changes);
FIELD(Event, pending, v4l2_event, pending);
FIELD(Event, tv_sec,  v4l2_event, timestamp);
FIELD(Event, id,      v4l2_event, id);

SIZE(Decoder_cmd, v4l2_decoder_cmd);
SIZE(Selection, v4l2_selection);
FIELD(Selection, r, v4l2_selection, r);
SIZE(Control, v4l2_control);
SIZE(Ext_controls, v4l2_ext_controls);
FIELD(Ext_controls, count,     v4l2_ext_controls, count);
FIELD(Ext_controls, error_idx, v4l2_ext_controls, error_idx);
FIELD(Ext_controls, controls,  v4l2_ext_controls, controls);
SIZE(Ext_control, v4l2_ext_control);
FIELD(Ext_control, value, v4l2_ext_control, value);

IOCTL(ENUM_FMT); IOCTL(G_FMT); IOCTL(S_FMT); IOCTL(TRY_FMT); IOCTL(REQBUFS);
IOCTL(QUERYBUF); IOCTL(QBUF); IOCTL(STREAMON); IOCTL(STREAMOFF); IOCTL(G_CTRL);
IOCTL(G_EXT_CTRLS); IOCTL(ENUM_FRAMESIZES); IOCTL(SUBSCRIBE_EVENT);
IOCTL(UNSUBSCRIBE_EVENT); IOCTL(G_SELECTION); IOCTL(S_SELECTION);
IOCTL(DECODER_CMD); IOCTL(TRY_DECODER_CMD);

VALUE(CAP_VIDEO_M2M_MPLANE); VALUE(CAP_EXT_PIX_FORMAT); VALUE(CAP_STREAMING);
VALUE(MEMORY_MMAP); VALUE(MEMORY_DMABUF); VALUE(FIELD_NONE); VALUE(FMT_FLAG_COMPRESSED);
VALUE(BUF_FLAG_QUEUED); VALUE(BUF_FLAG_ERROR); VALUE(BUF_FLAG_TIMESTAMP_COPY);
VALUE(BUF_FLAG_LAST); VALUE(CID_MIN_BUFFERS_FOR_CAPTURE); VALUE(EVENT_ALL);
VALUE(EVENT_EOS); VALUE(EVENT_SOURCE_CHANGE); VALUE(DEC_CMD_START); VALUE(DEC_CMD_STOP);
static_assert(V4l2::FRMSIZE_STEPWISE    == V4L2_FRMSIZE_TYPE_STEPWISE);
static_assert(V4l2::BUF_CAP_MMAP        == V4L2_BUF_CAP_SUPPORTS_MMAP);
static_assert(V4l2::BUF_CAP_DMABUF      == V4L2_BUF_CAP_SUPPORTS_DMABUF);
static_assert(V4l2::BUF_CAP_ORPHANED    == V4L2_BUF_CAP_SUPPORTS_ORPHANED_BUFS);
static_assert(V4l2::SRC_CH_RESOLUTION   == V4L2_EVENT_SRC_CH_RESOLUTION);
static_assert(V4l2::SEL_CROP            == V4L2_SEL_TGT_CROP);
static_assert(V4l2::SEL_CROP_BOUNDS     == V4L2_SEL_TGT_CROP_BOUNDS);
static_assert(V4l2::SEL_COMPOSE         == V4L2_SEL_TGT_COMPOSE);
static_assert(V4l2::SEL_COMPOSE_BOUNDS  == V4L2_SEL_TGT_COMPOSE_BOUNDS);
static_assert(V4l2::TYPE_CAPTURE        == V4L2_BUF_TYPE_VIDEO_CAPTURE);
static_assert(V4l2::TYPE_CAPTURE_MPLANE == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE);
static_assert(V4l2::TYPE_OUTPUT_MPLANE  == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE);
static_assert(V4l2::fourcc("H264") == V4L2_PIX_FMT_H264);
static_assert(V4l2::fourcc("HEVC") == V4L2_PIX_FMT_HEVC);
static_assert(V4l2::fourcc("VP80") == V4L2_PIX_FMT_VP8);
static_assert(V4l2::fourcc("VP90") == V4L2_PIX_FMT_VP9);
static_assert(V4l2::fourcc("NV12") == V4L2_PIX_FMT_NV12);
static_assert(V4l2::fourcc("NM12") == V4L2_PIX_FMT_NV12M);

#ifdef VIRTIO_MEDIA

using u32 = uint32_t;
using u64 = uint64_t;
#define BIT(n) (1u << (n))
#define __LINUX_BITS_H
#define errno errno_
#include <protocol.h>

namespace P = Virtio_media_protocol;

static_assert(sizeof(P::Open_resp)   == sizeof(virtio_media_resp_open));
static_assert(sizeof(P::Mmap_resp)   == sizeof(virtio_media_resp_mmap));
static_assert(sizeof(P::Dqbuf_event) == sizeof(virtio_media_event_dqbuf));
static_assert(sizeof(P::V4l2_event)  == sizeof(virtio_media_event_event));
static_assert(offsetof(P::Dqbuf_event, planes) == offsetof(virtio_media_event_dqbuf, planes));
static_assert(offsetof(P::V4l2_event, event)   == offsetof(virtio_media_event_event, event));
static_assert(offsetof(P::Command, code)        == offsetof(virtio_media_cmd_ioctl, code));
static_assert(offsetof(P::Command, offset)      == offsetof(virtio_media_cmd_mmap, offset));
static_assert(offsetof(P::Command, driver_addr) == offsetof(virtio_media_cmd_munmap, driver_addr));
static_assert(int(P::CMD_IOCTL_SIZE)  == sizeof(virtio_media_cmd_ioctl));
static_assert(int(P::CMD_MMAP_SIZE)   == sizeof(virtio_media_cmd_mmap));
static_assert(int(P::CMD_MUNMAP_SIZE) == sizeof(virtio_media_cmd_munmap));
static_assert(int(P::CMD_CLOSE_SIZE)  == sizeof(virtio_media_cmd_close));
static_assert(P::CMD_OPEN == VIRTIO_MEDIA_CMD_OPEN && P::CMD_CLOSE == VIRTIO_MEDIA_CMD_CLOSE);
static_assert(P::CMD_IOCTL == VIRTIO_MEDIA_CMD_IOCTL && P::CMD_MMAP == VIRTIO_MEDIA_CMD_MMAP);
static_assert(P::CMD_MUNMAP == VIRTIO_MEDIA_CMD_MUNMAP);
static_assert(P::EVT_DQBUF == VIRTIO_MEDIA_EVT_DQBUF && P::EVT_EVENT == VIRTIO_MEDIA_EVT_EVENT);

#endif
