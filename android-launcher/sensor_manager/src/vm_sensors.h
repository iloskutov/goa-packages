/* SPDX-License-Identifier: MIT */
/*
 * Sensors over the virtio-console port "sensors": wire protocol.
 * See docs/sensors.md in meta-waydroid-vm.
 *
 * A byte stream in both directions; the transport may split or join
 * messages. Every message starts with struct vms_hdr. Little endian,
 * natural alignment, no padding beyond the reserved fields below.
 * Floats are IEEE 754 binary32 in Android's units and axes.
 */
#ifndef VM_SENSORS_H
#define VM_SENSORS_H

#include <stdint.h>

#define VMS_PORT_NAME   "sensors"
#define VMS_MAGIC       0x4e53u     /* bytes 'S' 'N' */
#define VMS_VERSION     1u
#define VMS_MAX_MSG     65536u      /* largest valid vms_hdr.length */

enum vms_type {
	/* guest -> host */
	VMS_HELLO  = 0x0001,
	VMS_SET    = 0x0002,
	VMS_FLUSH  = 0x0003,
	/* host -> guest */
	VMS_LIST   = 0x0081,
	VMS_EVENTS = 0x0082,
};

/*
 * Common header. length: the whole message including this header,
 * 8..VMS_MAX_MSG. A receiver skips messages of unknown types by length.
 * On a wrong magic or an invalid length it drops one byte and searches
 * for the magic again.
 */
struct vms_hdr {
	uint16_t magic;
	uint16_t type;
	uint32_t length;
};

/*
 * HELLO: the guest (re)starts the session. The host turns all sensors
 * off and answers with LIST.
 */
struct vms_hello {
	struct vms_hdr hdr;
	uint32_t version;           /* VMS_VERSION */
	uint32_t reserved;
};

/*
 * SET: period_ns > 0 turns the sensor on with this sampling period,
 * 0 turns it off. latency_ns: maximum report latency Android allows.
 */
struct vms_set {
	struct vms_hdr hdr;
	uint32_t sensor;            /* index from LIST */
	uint32_t reserved;
	int64_t  period_ns;
	int64_t  latency_ns;
};

/*
 * FLUSH: the host answers with a record of this sensor with
 * VMS_REC_FLUSH_COMPLETE, after the sensor's events queued before.
 */
struct vms_flush {
	struct vms_hdr hdr;
	uint32_t sensor;
	uint32_t reserved;
};

/*
 * LIST: count entries of entry_size bytes follow the header
 * (entry_size >= sizeof(struct vms_sensor); later versions may append
 * fields to an entry). length = 16 + count * entry_size.
 */
struct vms_list {
	struct vms_hdr hdr;
	uint32_t count;
	uint32_t entry_size;
};

/* Strings are UTF-8, NUL-padded, not necessarily NUL-terminated. */
struct vms_sensor {
	uint8_t  index;             /* used in SET, FLUSH and records; 0..count-1 */
	uint8_t  values;            /* number of payload floats; 0: u64 (step counter) */
	uint16_t reserved;
	uint32_t type;              /* Android sensor type */
	uint32_t flags;             /* Android sensor flags; the guest uses bits 0-3 */
	int32_t  min_delay_us;      /* Android minDelay (-1: one-shot, 0: on-change) */
	int32_t  max_delay_us;      /* Android maxDelay */
	float    max_range;
	float    resolution;
	float    power_ma;
	char     name[64];
	char     vendor[32];
	char     string_type[64];   /* e.g. "android.sensor.accelerometer" */
};

/*
 * EVENTS: count records follow the header, count = (length - 32) / 32.
 * Times are of one host clock (monotonic, any epoch). now_ns is read when
 * the message is written; record time = base_ns + time_ns, so one message
 * spans less than 2^32 ns.
 */
struct vms_events {
	struct vms_hdr hdr;
	uint32_t sequence;          /* +1 per EVENTS message since HELLO */
	uint32_t dropped;           /* events dropped by the host since HELLO */
	uint64_t now_ns;
	uint64_t base_ns;
};

#define VMS_REC_FLUSH_COMPLETE  0x0001u

struct vms_record {
	uint8_t  sensor;
	int8_t   accuracy;          /* Android SENSOR_STATUS_*, -1..3 */
	uint16_t flags;             /* VMS_REC_* */
	uint32_t time_ns;           /* since vms_events.base_ns */
	union {
		float    f[6];
		uint64_t u64;           /* step counter */
	} v;
};

#define VMS_RECORDS_PER_4K  ((4096 - sizeof(struct vms_events)) / sizeof(struct vms_record))

#ifdef __cplusplus
#define VMS_STATIC_ASSERT static_assert
#else
#define VMS_STATIC_ASSERT _Static_assert
#endif
VMS_STATIC_ASSERT(sizeof(struct vms_hdr)    ==   8, "vms_hdr");
VMS_STATIC_ASSERT(sizeof(struct vms_hello)  ==  16, "vms_hello");
VMS_STATIC_ASSERT(sizeof(struct vms_set)    ==  32, "vms_set");
VMS_STATIC_ASSERT(sizeof(struct vms_flush)  ==  16, "vms_flush");
VMS_STATIC_ASSERT(sizeof(struct vms_list)   ==  16, "vms_list");
VMS_STATIC_ASSERT(sizeof(struct vms_sensor) == 192, "vms_sensor");
VMS_STATIC_ASSERT(sizeof(struct vms_events) ==  32, "vms_events");
VMS_STATIC_ASSERT(sizeof(struct vms_record) ==  32, "vms_record");
VMS_STATIC_ASSERT(VMS_RECORDS_PER_4K == 127, "records per 4 KiB");

#endif /* VM_SENSORS_H */
