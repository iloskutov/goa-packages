/*
 * \brief  sensor_manager: Android's sensor manager for the phone's daemons
 * \date   2026-12-15
 *
 * Serves the AIDL interface android.frameworks.sensorservice.ISensorManager
 * (version 1) as an Android_binder service, which on Android lives in
 * system_server. The vendor's libsensorndkbridge, e.g. in gpsd, waits for
 * it. Without a sensor HAL, its sensor list is empty, and the default
 * sensor of every type does not exist.
 *
 * With '+ sensor_hal' in the config, it is a client of the sensor HAL
 * (android.hardware.sensors.ISensors/default) and announces its service
 * once the HAL is up: it logs the HAL's sensors and serves them, hands the
 * HAL its event queue, and passes the events of a sensor to each client
 * event queue (IEventQueue) that enabled it, as oneway 'onEvent' calls of
 * the client's IEventQueueCallback through the session's callback ring. A
 * sensor is active while a client queue or the channel 'motion' uses it,
 * at the shortest period asked for. It activates the accelerometer and
 * reports its latest value as report 'motion' (the channel of the same
 * name):
 *
 *   motion
 *   + accelerometer | x: -0.15 | y: 0.31 | z: 9.70      m/s^2
 *
 * On request, it activates a set of sensors for tests and reports their
 * latest events as report 'sensors' (the channel of that name): while
 * clients report the channel 'sensors_request' (the ROM here, any new
 * content is a request, every 30 s), until 'idle_timeout_s' (config,
 * default 60) after the last request:
 *
 *   sensors | active: yes
 *   + sensor | handle: 0x10001 | type: 1 | name: LSM6DSV Accelerometer
 *            | events: 1234 | v0: 0.110 | v1: 0.284 | v2: 9.792
 *
 * 'v0'... are the event's values as the HAL gives them: three for a
 * vector (Vec3), four for a quaternion (Vec4), one for a scalar, the count
 * of the step counter as 'v0'. The wake-up events (proximity) are not
 * acknowledged on the wake-lock queue, the multi-HAL times its wake lock
 * out.
 *
 * On request, it reports the motion state of the phone for the location
 * service's dead reckoning as report 'motion_state', every second: while
 * clients report the channel 'motion_state_request' (as 'sensors_request'),
 * it activates the step counter and the orientation sensor:
 *
 *   motion_state | seq: 17 | steps: 42 | heading_deg: 87 | heading_accuracy: 3 | still: yes
 *
 * 'steps' counts from the activation, 'heading_deg' is the azimuth of the
 * orientation sensor (clockwise from north, missing until its first
 * event), 'heading_accuracy' the status of that event (Android's 0
 * unreliable, 1 low, 2 medium, 3 high), and 'still' tells that the magnitude of the accelerometer, which
 * runs anyway, varied by less than 'still_std' (config, m/s^2, default
 * 0.08) in each of the last two seconds.
 *
 * Each Terminal session is a stream of the sensors (sensor_stream.h), with
 * the messages of vm_sensors.h, for the guest of a VMM: the client gets the
 * list of the standard sensors, turns each on with a period of its own, and
 * reads their events. The end of the session turns them off.
 *
 * The event queue and the wake-lock queue are fast message queues (FMQ)
 * of libfmq in dataspaces of their own, passed as file descriptors. The
 * HAL wakes their readers by a futex on a word in the queue, which reaches
 * no other component: the queue is polled, every 100 ms or at the pace of
 * the fastest sensor of a stream, at most every 10 ms.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_ram_dataspace.h>
#include <base/attached_rom_dataspace.h>
#include <os/reporter.h>
#include <base/heap.h>
#include <base/session_object.h>
#include <libc/component.h>
#include <root/component.h>
#include <timer_session/connection.h>
#include <terminal_session/terminal_session.h>

#include <math.h>
#include <stdio.h>
#include <time.h>

#include <android_binder/client.h>
#include <android_binder/parcel.h>
#include <android_binder/ring.h>
#include <android_binder_session/android_binder_session.h>

/* local includes */
#include "sensor_stream.h"

namespace Sensor_manager {

	using namespace Genode;

	struct User;
	struct Sensor_hal;
	struct Session_component;
	struct Root;
	struct Stream_session;
	struct Stream_root;
	struct Main;

	/* the methods of ISensorManager in declaration order */
	enum Code : uint32_t {
		CREATE_ASHMEM_DIRECT_CHANNEL = 1, CREATE_EVENT_QUEUE,
		CREATE_GRALLOC_DIRECT_CHANNEL, GET_DEFAULT_SENSOR, GET_SENSOR_LIST };

	/* the methods of IEventQueue and IEventQueueCallback */
	enum Queue_code : uint32_t { DISABLE_SENSOR = 1, ENABLE_SENSOR };
	enum Callback_code : uint32_t { ON_EVENT = 1 };

	/* parcelable: the non-null marker, then the size and the fields */
	static int32_t begin_parcelable(AParcel *p)
	{
		AParcel_writeInt32(p, 1);
		int32_t const start = AParcel_getDataPosition(p);
		AParcel_writeInt32(p, 0);
		return start;
	}

	static void end_parcelable(AParcel *p, int32_t start)
	{
		int32_t const end = AParcel_getDataPosition(p);
		AParcel_setDataPosition(p, start);
		AParcel_writeInt32(p, end - start);
		AParcel_setDataPosition(p, end);
	}

	/*
	 * Event of android.hardware.sensors in the event queue: timestamp,
	 * sensor handle and type, the payload's tag (int8) and its value
	 */
	enum { EVENT_SIZE = 96, EVENT_TIMESTAMP = 0, EVENT_HANDLE = 8,
	       EVENT_TYPE = 12, EVENT_TAG = 16, EVENT_VALUE = 24 };

	enum Payload_tag { VEC3 = 0, VEC4, UNCAL, META, SCALAR, STEP_COUNT };

	enum { SENSOR_TYPE_META_DATA = 0, SENSOR_TYPE_ACCELEROMETER = 1,
	       SENSOR_TYPE_ORIENTATION = 3, SENSOR_TYPE_STEP_COUNTER = 19 };

	/* an Event of the queue as parcelable, false for a payload not handled */
	static bool write_event(AParcel *p, uint8_t const *e)
	{
		int64_t timestamp = 0, steps = 0;
		int32_t handle = 0, type = 0;
		int8_t  tag = 0, status = 0;
		float   v[6] { };

		Genode::memcpy(&timestamp, e + EVENT_TIMESTAMP, 8);
		Genode::memcpy(&handle,    e + EVENT_HANDLE,    4);
		Genode::memcpy(&type,      e + EVENT_TYPE,      4);
		Genode::memcpy(&tag,       e + EVENT_TAG,       1);
		Genode::memcpy(v,          e + EVENT_VALUE,     sizeof(v));
		Genode::memcpy(&steps,     e + EVENT_VALUE,     8);
		Genode::memcpy(&status,    e + EVENT_VALUE + 12, 1);   /* Vec3: after x, y, z */

		auto floats = [&] (unsigned n) {
			int32_t const at = begin_parcelable(p);
			for (unsigned i = 0; i < n; i++) AParcel_writeFloat(p, v[i]);
			return at; };

		int32_t const event = begin_parcelable(p);
		AParcel_writeInt64(p, timestamp);
		AParcel_writeInt32(p, handle);
		AParcel_writeInt32(p, type);

		AParcel_writeInt32(p, 1);                   /* the union, non-null */
		AParcel_writeInt32(p, tag);
		switch (tag) {
		case VEC3:
		{
			int32_t const at = floats(3);
			AParcel_writeByte(p, status);
			end_parcelable(p, at);
			break;
		}
		case VEC4:       end_parcelable(p, floats(4)); break;
		case UNCAL:      end_parcelable(p, floats(6)); break;
		case SCALAR:     AParcel_writeFloat(p, v[0]);  break;
		case STEP_COUNT: AParcel_writeInt64(p, steps); break;
		default:         return false;
		}
		end_parcelable(p, event);
		return true;
	}

	enum { RESULT_NOT_EXIST = 1 };   /* ISensorManager's service-specific error */

	static char const *name(uint32_t code)
	{
		switch (code) {
		case CREATE_ASHMEM_DIRECT_CHANNEL:  return "createAshmemDirectChannel";
		case CREATE_EVENT_QUEUE:            return "createEventQueue";
		case CREATE_GRALLOC_DIRECT_CHANNEL: return "createGrallocDirectChannel";
		case GET_DEFAULT_SENSOR:            return "getDefaultSensor";
		case GET_SENSOR_LIST:               return "getSensorList";
		}
		return "unknown";
	}
}


/*
 * A holder of sensors: an event queue of a client
 */
struct Sensor_manager::User : Interface
{
	struct Rate { int64_t period_ns, latency_ns; };

	/* the rate of an enabled sensor, false if the sensor is not enabled */
	virtual bool rate(int32_t handle, Rate &) const = 0;

	/* an event of an enabled sensor */
	virtual void event(int32_t handle, uint8_t const *event) = 0;

	/* the HAL's answer to 'Sensor_hal::flush', to all users */
	virtual void flushed(int32_t handle) { (void)handle; }

	/* all events of a poll were passed */
	virtual void events_done() { }

	/* the longest time between two polls that suits the user */
	virtual uint64_t poll_us() const { return ~0ULL; }

	virtual void log_state() const = 0;
};


/*
 * Client of the sensor HAL: ISensors of android.hardware.sensors (AIDL)
 */
struct Sensor_manager::Sensor_hal : Noncopyable
{
	Sensor_hal(Sensor_hal const &) = delete;
	Sensor_hal &operator = (Sensor_hal const &) = delete;

	/* the methods of ISensors in declaration order */
	enum Code : uint32_t {
		ACTIVATE = 1, BATCH, CONFIG_DIRECT_REPORT, FLUSH, GET_SENSORS_LIST,
		INITIALIZE };

	enum { FLAG_WAKE_UP = 1 };

	using Client_conn = Android_binder::Client_conn;

	/* the service is announced once the HAL is up */
	struct Ready_handler : Interface { virtual void hal_ready() = 0; };

	/*
	 * Fast message queue of libfmq, synchronized read/write: the read and
	 * the write counter (bytes, 64 bit), the ring, the event-flag word
	 */
	struct Fmq
	{
		enum { READ_PTR = 0, WRITE_PTR = 8, DATA = 16 };

		size_t const quantum, count;

		static size_t _flag_offset(size_t quantum, size_t count) {
			return (DATA + quantum*count + 7) & ~size_t(7); }

		Attached_ram_dataspace ds;

		Fmq(Env &env, size_t quantum, size_t count)
		:
			quantum(quantum), count(count),
			ds(env.ram(), env.rm(), _flag_offset(quantum, count) + 4)
		{ }

		uint8_t *_at(size_t offset) { return ds.local_addr<uint8_t>() + offset; }

		uint64_t read_ptr()  { return __atomic_load_n((uint64_t *)_at(READ_PTR),  __ATOMIC_ACQUIRE); }
		uint64_t write_ptr() { return __atomic_load_n((uint64_t *)_at(WRITE_PTR), __ATOMIC_ACQUIRE); }

		void read_ptr(uint64_t v) { __atomic_store_n((uint64_t *)_at(READ_PTR), v, __ATOMIC_RELEASE); }

		uint8_t const *element(uint64_t ptr) { return _at(DATA + size_t(ptr % (quantum*count))); }

		/* MQDescriptor of the queue, its memory as file descriptor 'slot' */
		void write_descriptor(AParcel *p, int32_t slot) const
		{
			int32_t const desc = begin_parcelable(p);

			struct { int32_t offset; int64_t extent; } const grantors[] = {
				{ READ_PTR,  8 }, { WRITE_PTR, 8 }, { DATA, int64_t(quantum*count) },
				{ int32_t(_flag_offset(quantum, count)), 4 } };

			AParcel_writeInt32(p, 4);
			for (auto const &g : grantors) {
				int32_t const gd = begin_parcelable(p);
				AParcel_writeInt32(p, 0);            /* fdIndex */
				AParcel_writeInt32(p, g.offset);
				AParcel_writeInt64(p, g.extent);
				end_parcelable(p, gd);
			}

			int32_t const handle = begin_parcelable(p);   /* NativeHandle */
			AParcel_writeInt32(p, 1);                /* fds */
			AParcel_writeInt32(p, slot);
			AParcel_writeInt32(p, 0);                /* ints */
			end_parcelable(p, handle);

			AParcel_writeInt32(p, int32_t(quantum));
			AParcel_writeInt32(p, 1);                /* kSynchronizedReadWrite */
			end_parcelable(p, desc);
		}
	};

	/* ISensorsCallback: dynamic sensors, none here */
	struct Callback : Android_binder::Callback
	{
		void on_transact(uint32_t code, AParcel const &) override {
			log("sensor HAL: callback ", code); }
	};

	/*
	 * A sensor of the HAL: its SensorInfo as the HAL wrote it (with the
	 * non-null marker) in the copy of the list, its HAL state
	 */
	struct Sensor
	{
		int32_t handle, type, flags;
		size_t  offset, size;
		bool    active;
		User::Rate rate;
		vms_sensor info;                 /* for the streams */
		uint8_t    last[EVENT_SIZE];     /* the latest event since 'active' */
		bool       last_valid;
	};

	enum { MAX_SENSORS = 64, MAX_USERS = 16 };

	Env &_env;

	Ready_handler &_ready_handler;

	Heap _heap { _env.ram(), _env.rm() };

	Timer::Connection _timer { _env };

	Signal_handler<Sensor_hal> _timer_handler    { _env.ep(), *this, &Sensor_hal::_handle_timer };
	Signal_handler<Sensor_hal> _callback_handler { _env.ep(), *this, &Sensor_hal::_handle_callback };

	Client_conn _hal { _env, "android.hardware.sensors.ISensors/default" };

	Fmq _events     { _env, EVENT_SIZE, 512 };
	Fmq _wake_locks { _env, 4, 128 };

	Callback _callback { };

	/* the list of getSensorsList: count, then the SensorInfos */
	uint8_t *_list      = nullptr;
	size_t   _list_size = 0;

	Sensor   _sensors[MAX_SENSORS] { };
	unsigned _sensor_n = 0;

	User *_users[MAX_USERS] { };

	Expanding_reporter _motion { _env, "motion", "motion" };

	using Text = String<128>;

	/*
	 * The sensors of the channel 'sensors', by type (wake-up: the sensor of
	 * the type is one), active on request
	 */
	struct Test_sensor
	{
		int32_t  type;
		bool     wake_up;
		int32_t  handle;
		Text     name;
		unsigned long events;
		bool     valid;
		int8_t   tag;
		float    v[4];
		int64_t  steps;
	};

	enum { TEST_PERIOD_NS = 50*1000*1000 };

	Test_sensor _tests[10] {
		{ 1,     false, -1, { }, 0, false, 0, { }, 0 },   /* accelerometer */
		{ 4,     false, -1, { }, 0, false, 0, { }, 0 },   /* gyroscope */
		{ 2,     false, -1, { }, 0, false, 0, { }, 0 },   /* magnetic field */
		{ 3,     false, -1, { }, 0, false, 0, { }, 0 },   /* orientation */
		{ 5,     false, -1, { }, 0, false, 0, { }, 0 },   /* light */
		{ 6,     false, -1, { }, 0, false, 0, { }, 0 },   /* pressure */
		{ 8,     true,  -1, { }, 0, false, 0, { }, 0 },   /* proximity */
		{ 19,    false, -1, { }, 0, false, 0, { }, 0 },   /* step counter */
		{ 27,    false, -1, { }, 0, false, 0, { }, 0 },   /* device orientation */
		{ 65539, false, -1, { }, 0, false, 0, { }, 0 },   /* barometer temperature */
	};

	Attached_rom_dataspace _config  { _env, "config" };
	Attached_rom_dataspace _request { _env, "sensors_request" };

	Signal_handler<Sensor_hal> _request_handler { _env.ep(), *this, &Sensor_hal::_handle_request };

	Expanding_reporter _sensors_report { _env, "sensors", "sensors" };

	/* --- the motion state --- */

	Attached_rom_dataspace _motion_request { _env, "motion_state_request" };

	Signal_handler<Sensor_hal> _motion_request_handler {
		_env.ep(), *this, &Sensor_hal::_handle_motion_request };

	Expanding_reporter _motion_state { _env, "motion_state", "motion_state" };

	enum { MOTION_PERIOD_NS = 200*1000*1000 };

	int32_t  _step_counter = -1, _orientation = -1;   /* handles */
	bool     _motion_active     = false;
	uint64_t _motion_request_ms = 0;
	uint64_t _motion_report_ms  = 0;
	unsigned _motion_seq        = 0;

	bool     _steps_valid = false, _heading_valid = false;
	int64_t  _steps_base  = 0, _steps = 0;
	float    _heading     = 0;
	int8_t   _heading_accuracy = 0;

	/* the magnitude of the accelerometer in the current second */
	double   _acc_sum = 0, _acc_sum2 = 0;
	unsigned _acc_n   = 0;
	bool     _still_before = false, _still = false;

	double const _still_std = _config.node().attribute_value("still_std", 0.08);

	void _set_motion_active(bool active)
	{
		_motion_active = active;
		_steps_valid   = _heading_valid = false;
		_steps         = 0;
		log("motion state ", active ? "active" : "inactive");
		if (_step_counter >= 0) update(_step_counter);
		if (_orientation  >= 0) update(_orientation);
	}

	void _handle_motion_request()
	{
		_motion_request.update();
		if (!_polling) return;
		_motion_request_ms = _now_ms();
		if (!_motion_active) _set_motion_active(true);
	}

	void _motion_event(int32_t handle, uint8_t const *e)
	{
		if (handle == _step_counter) {
			int64_t count = 0;
			Genode::memcpy(&count, e + EVENT_VALUE, 8);
			if (!_steps_valid) { _steps_base = count; _steps_valid = true; }
			if (count >= _steps_base) _steps = count - _steps_base;
		}
		if (handle == _orientation) {
			Genode::memcpy(&_heading, e + EVENT_VALUE, sizeof(_heading));
			Genode::memcpy(&_heading_accuracy, e + EVENT_VALUE + 12, 1);   /* Vec3: after x, y, z */
			_heading_valid = true;
		}
	}

	void _accel_sample(float const v[3])
	{
		double const m = sqrt(double(v[0])*v[0] + double(v[1])*v[1] + double(v[2])*v[2]);
		_acc_sum  += m;
		_acc_sum2 += m*m;
		_acc_n++;
	}

	/* every second: the stillness of the second, the report */
	void _motion_tick()
	{
		uint64_t const now = _now_ms();
		if (now - _motion_report_ms < 1000) return;
		_motion_report_ms = now;

		bool still_now = false;
		if (_acc_n > 10) {
			double const mean = _acc_sum/_acc_n;
			double const var  = _acc_sum2/_acc_n - mean*mean;
			still_now = var < _still_std*_still_std;
		}
		_still        = still_now && _still_before;
		_still_before = still_now;
		_acc_sum = _acc_sum2 = 0;
		_acc_n   = 0;

		if (!_motion_active) return;

		if (now - _motion_request_ms > _idle_timeout_s*1000ULL) {
			_set_motion_active(false);
			return;
		}
		_motion_state.generate([&] (Generator &g) {
			g.attribute("seq",   ++_motion_seq);
			g.attribute("steps", _steps);
			if (_heading_valid) {
				g.attribute("heading_deg", unsigned(_heading + 0.5f) % 360);
				g.attribute("heading_accuracy", int(_heading_accuracy));
			}
			g.attribute("still", _still);
		});
	}

	unsigned const _idle_timeout_s =
		_config.node().attribute_value("idle_timeout_s", 60U);

	bool     _tests_active    = false;
	uint64_t _last_request_ms = 0;
	bool     _tests_changed   = false;

	/* 'curr_time' would switch '_timer' to timeouts, without '_timer_handler' */
	uint64_t _now_ms() { return _timer.elapsed_ms(); }

	Test_sensor *_test(int32_t handle)
	{
		for (Test_sensor &t : _tests)
			if (t.handle == handle && handle >= 0) return &t;
		return nullptr;
	}

	void _set_tests_active(bool active)
	{
		_tests_active = active;
		log("sensors for tests ", active ? "active" : "inactive");
		for (Test_sensor &t : _tests)
			if (t.handle >= 0) update(t.handle);
		_tests_changed = true;
	}

	void _handle_request()
	{
		_request.update();
		if (!_polling) return;
		_last_request_ms = _now_ms();
		if (!_tests_active) _set_tests_active(true);
	}

	void _check_test_timeout()
	{
		if (_tests_active && _now_ms() - _last_request_ms > _idle_timeout_s*1000ULL)
			_set_tests_active(false);
	}

	void _store_test_event(Test_sensor &t, uint8_t const *e)
	{
		Genode::memcpy(&t.tag,   e + EVENT_TAG,   1);
		Genode::memcpy(t.v,      e + EVENT_VALUE, sizeof(t.v));
		Genode::memcpy(&t.steps, e + EVENT_VALUE, 8);
		t.events++;
		t.valid = true;
		_tests_changed = true;
	}

	void _report_tests()
	{
		if (!_tests_changed) return;
		_tests_changed = false;

		_sensors_report.generate([&] (Generator &g) {
			g.attribute("active", _tests_active);
			for (Test_sensor const &t : _tests) {
				if (t.handle < 0) continue;
				g.node("sensor", [&] {
					g.attribute("handle", String<16>(Hex(t.handle)));
					g.attribute("type",   t.type);
					g.attribute("name",   t.name);
					g.attribute("events", t.events);
					if (!t.valid) return;
					if (t.tag == STEP_COUNT) {
						g.attribute("v0", t.steps);
						return;
					}
					unsigned const n = t.tag == VEC3 ? 3 : t.tag == VEC4 ? 4 : 1;
					char const *names[] = { "v0", "v1", "v2", "v3" };
					for (unsigned i = 0; i < n; i++) {
						char buf[24];
						snprintf(buf, sizeof(buf), "%.3f", double(t.v[i]));
						g.attribute(names[i], String<24>(Cstring(buf)));
					}
				});
			}
		});
	}

	using Value = String<16>;

	Value _reported[3] { };   /* the values of the last report */   /* the values of the last report */

	static Value _fmt(float v)
	{
		char buf[16];
		snprintf(buf, sizeof(buf), "%.2f", double(v));
		return Value(Cstring(buf));
	}

	int32_t _accel = -1;            /* handle of the accelerometer */
	float   _accel_last[3] { };     /* its latest event, new since the last report */
	bool    _accel_got = false;
	bool    _polling = false;

	unsigned long _accel_events = 0;
	unsigned      _polls = 0;

	/*
	 * The queue is polled every 100 ms, and for the streams at the pace of
	 * their fastest sensor, at most every 10 ms. The events of one poll are
	 * one message of a stream.
	 */
	enum { POLL_US = 100*1000, POLL_MIN_US = 10*1000 };

	uint64_t _poll_us      = 0;
	uint64_t _last_tick_ms = 0;   /* reports, not faster than POLL_US */

	void _update_poll_period()
	{
		uint64_t period_us = POLL_US;
		for (User const *u : _users)
			if (u) period_us = min(period_us, u->poll_us());
		period_us = max(period_us, uint64_t(POLL_MIN_US));

		if (!_polling || period_us == _poll_us) return;
		_poll_us = period_us;
		_timer.trigger_periodic(_poll_us);
	}

	void _handle_timer() { if (_polling) _poll(); else _connect(); }

	void _handle_callback() { _hal.drain(); }

	Sensor *_sensor(int32_t handle)
	{
		for (unsigned i = 0; i < _sensor_n; i++)
			if (_sensors[i].handle == handle) return &_sensors[i];
		return nullptr;
	}

	/* the HAL's program exports the instance after it is up: retry */
	void _connect()
	{
		switch (_hal.open()) {
		case Client_conn::Open_result::OK:     break;
		case Client_conn::Open_result::DENIED: _timer.trigger_once(500*1000); return;
		case Client_conn::Open_result::FAILED: error("sensor HAL: session failed"); return;
		}
		if (!_load_sensors() || !_initialize()) return;

		if (_accel < 0) warning("sensor HAL: no accelerometer");
		else            update(_accel);

		_polling = true;
		_update_poll_period();
		_ready_handler.hal_ready();
	}

	/* two-way call without results, false on failure */
	bool _call(Code code, auto const &write_args, char const *what)
	{
		AParcel *in    = Android_binder::parcel_create();
		AParcel *reply = Android_binder::parcel_create();
		binder_status_t status = STATUS_OK;
		AStatus *result = nullptr;
		bool ok = false;

		if (in && reply) {
			Android_binder::set_binder_codec(in, &_hal.codec());
			write_args(in);
			ok = _hal.transact(code, *in, false, reply, &status) == Client_conn::Transact_result::OK
			  && status == STATUS_OK
			  && AParcel_readStatusHeader(reply, &result) == STATUS_OK
			  && AStatus_isOk(result);
		}
		if (!ok)
			error("sensor HAL: ", what, " failed, status ", status,
			      result ? " exception " : "", result ? AStatus_getExceptionCode(result) : 0);

		if (result) AStatus_delete(result);
		if (reply)  AParcel_delete(reply);
		if (in)     AParcel_delete(in);
		return ok;
	}

	bool _initialize()
	{
		enum { EVENTS_FD = 0, WAKE_LOCKS_FD = 1 };

		if (_hal.register_callback(_callback) < 0
		 || !_hal.fd_dataspace(EVENTS_FD,     _events.ds.cap())
		 || !_hal.fd_dataspace(WAKE_LOCKS_FD, _wake_locks.ds.cap())) {
			error("sensor HAL: cannot pass the queues");
			return false;
		}
		_hal.callback_sigh(_callback_handler);

		if (!_call(INITIALIZE, [&] (AParcel *in) {
			_events.write_descriptor(in, EVENTS_FD);
			_wake_locks.write_descriptor(in, WAKE_LOCKS_FD);
			AParcel_writeStrongBinder(in, Client_conn::binder(_callback)); }, "initialize"))
			return false;

		log("sensor HAL: initialized, event queue of ", _events.count, " events");
		return true;
	}

	void _report_motion(float const v[3])
	{
		/* a report on a change, in steps of 0.01 m/s^2 */
		Value const now[3] { _fmt(v[0]), _fmt(v[1]), _fmt(v[2]) };
		if (now[0] == _reported[0] && now[1] == _reported[1] && now[2] == _reported[2])
			return;

		_motion.generate([&] (Generator &g) {
			g.node("accelerometer", [&] {
				g.attribute("x", now[0]);
				g.attribute("y", now[1]);
				g.attribute("z", now[2]); }); });
		for (unsigned i = 0; i < 3; i++) _reported[i] = now[i];
	}

	void _poll()
	{
		uint64_t       r = _events.read_ptr();
		uint64_t const w = _events.write_ptr();

		for (; r < w; r += EVENT_SIZE) {
			uint8_t const *e = _events.element(r);
			int32_t handle = 0, type = 0;
			Genode::memcpy(&handle, e + EVENT_HANDLE, 4);
			Genode::memcpy(&type,   e + EVENT_TYPE,   4);

			/* meta-data events (flush complete) carry the sensor's handle */
			if (type == SENSOR_TYPE_META_DATA) {
				for (User *u : _users) if (u) u->flushed(handle);
				continue;
			}

			if (Sensor *s = _sensor(handle)) {

				/*
				 * The accelerometer and the gyroscope send events of
				 * type 33 (additional info) under their handle, whose
				 * payload is no value of the sensor.
				 */
				if (type != s->type) {
					if (!_other_types++)
						log("skip events of type ", type, " of sensor type ", s->type);
					continue;
				}

				if (Sensor_stream::mode(uint32_t(s->flags)) == Sensor_stream::CONTINUOUS)
					_update_clock(e);

				Genode::memcpy(s->last, e, EVENT_SIZE);
				s->last_valid = true;
				/* a one-shot sensor turns itself off, its users follow */
				if (Sensor_stream::mode(uint32_t(s->flags)) == Sensor_stream::ONE_SHOT)
					s->active = false;
			}

			User::Rate rate { };
			for (User *u : _users)
				if (u && u->rate(handle, rate)) u->event(handle, e);

			if (_tests_active)
				if (Test_sensor *t = _test(handle)) _store_test_event(*t, e);

			if (_motion_active) _motion_event(handle, e);

			if (handle != _accel || type != SENSOR_TYPE_ACCELEROMETER) continue;

			Genode::memcpy(_accel_last, e + EVENT_VALUE, sizeof(_accel_last));
			_accel_sample(_accel_last);
			_accel_events++;
			_accel_got = true;
		}
		_events.read_ptr(r);

		for (User *u : _users) if (u) u->events_done();

		if (_now_ms() - _last_tick_ms < POLL_US/1000 - POLL_MIN_US/2000) return;
		_last_tick_ms = _now_ms();

		_check_test_timeout();
		_report_tests();
		_motion_tick();

		if (!_accel_got) return;
		_accel_got = false;

		_report_motion(_accel_last);

		/* the latest event every 10 s, the queues of the clients every minute */
		if (_polls % 100 == 0)
			log("accelerometer: x ", _accel_last[0], " y ", _accel_last[1],
			    " z ", _accel_last[2], " m/s^2 (",
			    _accel_events, " events)");
		if (_polls % 600 == 0)
			for (User const *u : _users) if (u) u->log_state();
		_polls++;
	}

	static Text _read_string(AParcel const *p)
	{
		char buf[128] { };
		struct Buf { char *ptr; size_t len; } b { buf, sizeof(buf) };

		auto alloc = [] (void *data, int32_t len, char **out) {
			Buf &b = *(Buf *)data;
			if (len < 0 || size_t(len) > b.len) return false;
			*out = b.ptr;
			return true;
		};
		return AParcel_readString(p, &b, alloc) == STATUS_OK ? Text(Cstring(buf)) : Text("?");
	}

	/* the number of floats in an event of the standard types, 0: a 64-bit count */
	static uint8_t _values(int32_t type)
	{
		switch (type) {
		case 1: case 2: case 3: case 4: case 9: case 10: return 3;
		case 11: case 20:                                return 5;
		case 15:                                         return 4;
		case 14: case 16: case 35:                       return 6;
		case SENSOR_TYPE_STEP_COUNTER:                   return 0;
		default:                                         return 1;
		}
	}

	/*
	 * One SensorInfo: its size, then the fields in declaration order,
	 * after its non-null marker in the list at 'list'
	 */
	void _load_sensor_info(AParcel const *p, int32_t list)
	{
		int32_t const start = AParcel_getDataPosition(p);

		int32_t size = 0, handle = 0, version = 0, type = 0, min_delay = 0,
		        fifo_reserved = 0, fifo_max = 0, max_delay = 0, flags = 0;
		float   max_range = 0, resolution = 0, power = 0;

		AParcel_readInt32(p, &size);
		AParcel_readInt32(p, &handle);
		Text const name   = _read_string(p);
		Text const vendor = _read_string(p);
		AParcel_readInt32(p, &version);
		AParcel_readInt32(p, &type);
		Text const type_name = _read_string(p);
		AParcel_readFloat(p, &max_range);
		AParcel_readFloat(p, &resolution);
		AParcel_readFloat(p, &power);
		AParcel_readInt32(p, &min_delay);
		AParcel_readInt32(p, &fifo_reserved);
		AParcel_readInt32(p, &fifo_max);
		(void)_read_string(p);                       /* requiredPermission */
		AParcel_readInt32(p, &max_delay);
		AParcel_readInt32(p, &flags);

		if (type == SENSOR_TYPE_ACCELEROMETER && !(flags & FLAG_WAKE_UP) && _accel < 0)
			_accel = handle;
		if (type == SENSOR_TYPE_STEP_COUNTER && !(flags & FLAG_WAKE_UP) && _step_counter < 0)
			_step_counter = handle;
		if (type == SENSOR_TYPE_ORIENTATION && !(flags & FLAG_WAKE_UP) && _orientation < 0)
			_orientation = handle;

		for (Test_sensor &t : _tests)
			if (t.type == type && t.wake_up == bool(flags & FLAG_WAKE_UP) && t.handle < 0) {
				t.handle = handle;
				t.name   = name;
			}

		log("sensor ", Hex(handle), " '", name, "' (", vendor, ") type ", type,
		    " ", type_name, " range ", max_range, " resolution ", resolution,
		    " delay ", min_delay, "-", max_delay, " us flags ", Hex(flags));

		AParcel_setDataPosition(p, start + size);   /* fields of later versions */

		vms_sensor info { };
		info.type         = uint32_t(type);
		info.flags        = uint32_t(flags);
		info.values       = _values(type);
		info.min_delay_us = min_delay;
		info.max_delay_us = max_delay;
		info.max_range    = max_range;
		info.resolution   = resolution;
		info.power_ma     = power;
		copy_cstring(info.name,        name.string(),      sizeof(info.name));
		copy_cstring(info.vendor,      vendor.string(),    sizeof(info.vendor));
		copy_cstring(info.string_type, type_name.string(), sizeof(info.string_type));

		if (_sensor_n < MAX_SENSORS)
			_sensors[_sensor_n++] = { handle, type, flags, size_t(start - 4 - list),
			                          size_t(size) + 4, false, { 0, 0 }, info, { }, false };
		else
			warning("sensor ", Hex(handle), " beyond the table");
	}

	bool _load_sensors()
	{
		AParcel *in    = Android_binder::parcel_create();
		AParcel *reply = Android_binder::parcel_create();
		binder_status_t status = STATUS_OK;
		AStatus *result = nullptr;
		int32_t  count  = 0, list = 0;
		bool     ok     = false;

		if (!in || !reply
		 || _hal.transact(GET_SENSORS_LIST, *in, false, reply, &status) != Client_conn::Transact_result::OK
		 || status != STATUS_OK
		 || AParcel_readStatusHeader(reply, &result) != STATUS_OK
		 || !AStatus_isOk(result)
		 || (list = AParcel_getDataPosition(reply)) < 0
		 || AParcel_readInt32(reply, &count) != STATUS_OK) {
			error("sensor HAL: getSensorsList failed, status ", status);
		} else {
			log("sensor HAL: ", count, " sensors");
			for (int32_t i = 0; i < count; i++) {
				int32_t non_null = 0;
				AParcel_readInt32(reply, &non_null);
				if (non_null) _load_sensor_info(reply, list);
			}
			_list_size = size_t(AParcel_getDataPosition(reply) - list);
			_list = (uint8_t *)_heap.alloc(_list_size);
			Genode::memcpy(_list, Android_binder::parcel_data(reply) + list, _list_size);
			ok = true;
		}
		if (result) AStatus_delete(result);
		if (reply)  AParcel_delete(reply);
		if (in)     AParcel_delete(in);
		return ok;
	}

	Sensor_hal(Env &env, Ready_handler &ready_handler)
	:
		_env(env), _ready_handler(ready_handler)
	{
		_timer.sigh(_timer_handler);
		_request.sigh(_request_handler);
		_motion_request.sigh(_motion_request_handler);
		_connect();
	}

	/* --- interface of the sessions --- */

	bool known(int32_t handle) { return _sensor(handle) != nullptr; }

	Sensor const *sensor(int32_t handle) const
	{
		for (unsigned i = 0; i < _sensor_n; i++)
			if (_sensors[i].handle == handle) return &_sensors[i];
		return nullptr;
	}

	bool ready() const { return _polling; }

	/* the current time on the clock of the events */
	uint64_t event_clock_ns() const {
		return uint64_t(_monotonic_ns() + _clock_offset_ns); }

	void for_each_sensor(auto const &fn) const
	{
		for (unsigned i = 0; i < _sensor_n; i++) fn(_sensors[i]);
	}

	unsigned _other_types = 0;

	/*
	 * The events have the time of the AoC driver's timer session, which
	 * started at another moment than the one of this component. The
	 * freshest event tells the difference, as none is of the future.
	 */
	int64_t _clock_offset_ns = 0;
	bool    _clock_valid     = false;

	static int64_t _monotonic_ns()
	{
		timespec ts { };
		clock_gettime(CLOCK_MONOTONIC, &ts);
		return int64_t(ts.tv_sec)*1000000000 + ts.tv_nsec;
	}

	void _update_clock(uint8_t const *e)
	{
		int64_t time = 0;
		Genode::memcpy(&time, e + EVENT_TIMESTAMP, 8);
		int64_t const offset = time - _monotonic_ns();
		if (_clock_valid && offset <= _clock_offset_ns) return;
		_clock_offset_ns = offset;
		_clock_valid     = true;
	}

	/* the poll period follows the users */
	void poll_period_changed() { _update_poll_period(); }

	/* answered by 'User::flushed' */
	bool flush(int32_t handle)
	{
		Sensor const *s = _sensor(handle);
		return s && s->active && _call(FLUSH, [&] (AParcel *in) {
			AParcel_writeInt32(in, handle); }, "flush");
	}

	/* bytes as the HAL wrote them, all of them int32 words */
	static void _append(AParcel *p, uint8_t const *bytes, size_t size)
	{
		for (size_t i = 0; i + 4 <= size; i += 4) {
			int32_t w = 0;
			Genode::memcpy(&w, bytes + i, 4);
			AParcel_writeInt32(p, w);
		}
	}

	/* the SensorInfo[] of getSensorList */
	void write_sensor_list(AParcel *p) const { _append(p, _list, _list_size); }

	/*
	 * The default sensor of a type: as Android's sensor manager, the first
	 * sensor of the type, wake-up only for the types that are wake-up by
	 * default
	 */
	Sensor const *default_sensor(int32_t type) const
	{
		bool const wake_up = type == 8  || type == 17 || type == 22 || type == 23
		                  || type == 24 || type == 25 || type == 26 || type == 32
		                  || type == 34;
		for (unsigned i = 0; i < _sensor_n; i++) {
			Sensor const &s = _sensors[i];
			if (s.type == type && bool(s.flags & FLAG_WAKE_UP) == wake_up)
				return &s;
		}
		return nullptr;
	}

	/* the SensorInfo of getDefaultSensor, with its non-null marker */
	void write_sensor(AParcel *p, Sensor const &s) const { _append(p, _list + s.offset, s.size); }

	void add(User &user)
	{
		for (User *&u : _users) if (!u) { u = &user; return; }
		error("sensor_manager: too many event queues");
	}

	void remove(User &user)
	{
		for (User *&u : _users) if (u == &user) u = nullptr;
	}

	/*
	 * Bring the HAL state of a sensor in line with its users: active while
	 * a user enabled it, at the shortest period and latency
	 */
	void update(int32_t handle)
	{
		Sensor *s = _sensor(handle);
		if (!s) return;

		bool       want = false;
		User::Rate rate { INT64_MAX, INT64_MAX };

		auto use = [&] (User::Rate const &r) {
			want = true;
			rate.period_ns  = min(rate.period_ns,  r.period_ns);
			rate.latency_ns = min(rate.latency_ns, r.latency_ns); };

		if (handle == _accel) use({ 20*1000*1000, 0 });   /* channel 'motion', 50 Hz */

		if (_tests_active && _test(handle)) use({ TEST_PERIOD_NS, 0 });

		if (_motion_active && (handle == _step_counter || handle == _orientation))
			use({ MOTION_PERIOD_NS, 0 });

		for (User const *u : _users) {
			User::Rate r { };
			if (u && u->rate(handle, r)) use(r);
		}

		if (want && (!s->active || rate.period_ns  != s->rate.period_ns
		                        || rate.latency_ns != s->rate.latency_ns)) {
			if (!_call(BATCH, [&] (AParcel *in) {
				AParcel_writeInt32(in, handle);
				AParcel_writeInt64(in, rate.period_ns);
				AParcel_writeInt64(in, rate.latency_ns); }, "batch"))
				return;
			s->rate = rate;
		}
		if (want != s->active) {
			if (!_call(ACTIVATE, [&] (AParcel *in) {
				AParcel_writeInt32(in, handle);
				AParcel_writeBool(in, want); }, "activate"))
				return;
			s->active     = want;
			s->last_valid = false;
		}
		log("sensor ", Hex(handle), want ? " active, period " : " inactive",
		    want ? rate.period_ns/1000 : 0, want ? " us" : "");
	}
};


struct Sensor_manager::Session_component
:
	Session_object<Android_binder_session::Session>
{
	Session_component(Session_component const &) = delete;
	Session_component &operator = (Session_component const &) = delete;

	/*
	 * An IEventQueue of the client: its callback object, the sensors it
	 * enabled
	 */
	struct Queue : User
	{
		Session_component &session;

		uint32_t const handle;     /* server object of the client's proxy */
		uint32_t const callback;   /* client object IEventQueueCallback */

		enum { MAX_ENABLED = 8 };

		struct Enabled { int32_t handle; Rate rate; unsigned long events; } enabled[MAX_ENABLED] { };

		unsigned enabled_n = 0;

		unsigned enables = 0;              /* enableSensor calls so far */

		Queue(Session_component &session, uint32_t handle, uint32_t callback)
		: session(session), handle(handle), callback(callback) { }

		Enabled *_find(int32_t h)
		{
			for (unsigned i = 0; i < enabled_n; i++)
				if (enabled[i].handle == h) return &enabled[i];
			return nullptr;
		}

		bool enable(int32_t h, Rate const &rate)
		{
			enables++;
			if (Enabled *e = _find(h)) { e->rate = rate; return true; }
			if (enabled_n == MAX_ENABLED) return false;
			enabled[enabled_n++] = { h, rate, 0 };
			return true;
		}

		void disable(int32_t h)
		{
			if (Enabled *e = _find(h)) *e = enabled[--enabled_n];
		}

		bool rate(int32_t h, Rate &r) const override
		{
			for (unsigned i = 0; i < enabled_n; i++)
				if (enabled[i].handle == h) { r = enabled[i].rate; return true; }
			return false;
		}

		void log_state() const override
		{
			log(session.label(), ": queue ", handle, ": ", enabled_n, " sensors enabled (",
			    enables, " enableSensor calls)");
			for (unsigned i = 0; i < enabled_n; i++)
				log(session.label(), ": queue ", handle, ": sensor ", Hex(enabled[i].handle),
				    " period ", enabled[i].rate.period_ns/1000, " us: ",
				    enabled[i].events, " events passed");
		}

		void event(int32_t h, uint8_t const *e) override
		{
			Enabled *en = _find(h);
			if (!en) return;
			if (session.push_event(callback, e) && en->events++ == 0)
				log(session.label(), ": queue ", handle, ": first event of sensor ", Hex(h));
		}
	};

	enum { MAX_QUEUES = 4 };

	Env &_env;

	Sensor_hal *_hal;

	Accounted_ram_allocator _ram { _env.ram(), _ram_quota_guard(), _cap_quota_guard() };

	/* transaction area, then the callback ring */
	Attached_ram_dataspace _ds { _ram, _env.rm(), TXN_SIZE + RING_SIZE };

	Android_binder::Ring _ring { _ds.local_addr<uint8_t>() + TXN_SIZE, RING_SIZE };

	Signal_context_capability _callback_sigh { };

	Constructible<Queue> _queues[MAX_QUEUES] { };

	unsigned _calls[GET_SENSOR_LIST + 1] { };

	unsigned long _dropped = 0;

	Session_component(Env &env, Resources const &resources, Label const &label,
	                  Sensor_hal *hal)
	:
		Session_object(env.ep(), resources, label), _env(env), _hal(hal)
	{
		_ring.init();
	}

	~Session_component()
	{
		for (Constructible<Queue> &q : _queues) {
			if (!q.constructed()) continue;
			_hal->remove(*q);
			while (q->enabled_n) {
				int32_t const h = q->enabled[0].handle;
				q->disable(h);
				_hal->update(h);
			}
			q.destruct();
		}
	}

	/* oneway onEvent of the client's callback object */
	bool push_event(uint32_t callback, uint8_t const *e)
	{
		AParcel *p = Android_binder::parcel_create();
		bool ok = p && write_event(p, e)
		       && _ring.push(callback, ON_EVENT, Android_binder::parcel_data(p),
		                     uint32_t(Android_binder::parcel_size(p)));
		if (p) AParcel_delete(p);

		if (ok && _callback_sigh.valid())
			Signal_transmitter(_callback_sigh).submit();
		if (!ok && _dropped++ % 1000 == 0)
			warning(label(), ": event dropped (", _dropped, " so far)");
		return ok;
	}

	static binder_status_t _status(AParcel *out, AStatus *s)
	{
		binder_status_t const r = AParcel_writeStatusHeader(out, s);
		AStatus_delete(s);
		return r;
	}

	binder_status_t _create_event_queue(AParcel const *in, AParcel *out)
	{
		int32_t kind = 0, callback = 0;
		AParcel_readInt32(in, &kind);
		AParcel_readInt32(in, &callback);
		if (kind != BINDER_CLIENT)
			return _status(out, AStatus_fromExceptionCode(EX_ILLEGAL_ARGUMENT));

		for (unsigned i = 0; i < MAX_QUEUES; i++) {
			if (_queues[i].constructed()) continue;
			_queues[i].construct(*this, i + 1, uint32_t(callback));
			_hal->add(*_queues[i]);
			log(label(), ": event queue ", i + 1, " for callback ", callback);

			binder_status_t const r = _status(out, AStatus_newOk());
			if (r != STATUS_OK) return r;
			AParcel_writeInt32(out, BINDER_SERVER);
			return AParcel_writeInt32(out, int32_t(i + 1));
		}
		return _status(out, AStatus_fromExceptionCode(EX_ILLEGAL_STATE));
	}

	/* the reply of 'code' of ISensorManager, status and results */
	binder_status_t _reply(uint32_t code, AParcel const *in, AParcel *out)
	{
		switch (code) {

		case GET_SENSOR_LIST:
		{
			binder_status_t const r = _status(out, AStatus_newOk());
			if (r != STATUS_OK) return r;
			if (_hal) _hal->write_sensor_list(out);
			else      AParcel_writeParcelableArray(out, nullptr, 0, nullptr);
			return STATUS_OK;
		}

		case GET_DEFAULT_SENSOR:
		{
			int32_t type = 0;
			AParcel_readInt32(in, &type);
			Sensor_hal::Sensor const *s = _hal ? _hal->default_sensor(type) : nullptr;
			if (s) log(label(), ": default sensor of type ", type, ": ", Hex(s->handle));
			else   log(label(), ": default sensor of type ", type, ": none");
			if (!s)
				return _status(out, AStatus_fromServiceSpecificError(RESULT_NOT_EXIST));
			binder_status_t const r = _status(out, AStatus_newOk());
			if (r == STATUS_OK) _hal->write_sensor(out, *s);
			return r;
		}

		case CREATE_EVENT_QUEUE:
			if (_hal) return _create_event_queue(in, out);
			[[fallthrough]];

		case CREATE_ASHMEM_DIRECT_CHANNEL:
		case CREATE_GRALLOC_DIRECT_CHANNEL:
			return _status(out, AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
		}
		return STATUS_UNKNOWN_TRANSACTION;
	}

	/* the reply of 'code' of the IEventQueue 'handle' */
	binder_status_t _queue_reply(uint32_t handle, uint32_t code, AParcel const *in, AParcel *out)
	{
		if (handle > MAX_QUEUES || !_queues[handle - 1].constructed()) {
			warning(label(), ": transaction on unknown object ", handle);
			return STATUS_DEAD_OBJECT;
		}
		Queue &q = *_queues[handle - 1];

		int32_t sensor = 0, period_us = 0;
		int64_t latency_us = 0;
		AParcel_readInt32(in, &sensor);

		if (!_hal->known(sensor))
			return _status(out, AStatus_fromExceptionCode(EX_ILLEGAL_ARGUMENT));

		switch (code) {

		case ENABLE_SENSOR:
			AParcel_readInt32(in, &period_us);
			AParcel_readInt64(in, &latency_us);
			log(label(), ": queue ", handle, ": enable sensor ", Hex(sensor),
			    " period ", period_us, " us latency ", latency_us, " us");
			if (!q.enable(sensor, { int64_t(period_us)*1000, latency_us*1000 }))
				return _status(out, AStatus_fromExceptionCode(EX_ILLEGAL_STATE));
			_hal->update(sensor);
			return _status(out, AStatus_newOk());

		case DISABLE_SENSOR:
			log(label(), ": queue ", handle, ": disable sensor ", Hex(sensor));
			q.disable(sensor);
			_hal->update(sensor);
			return _status(out, AStatus_newOk());
		}
		return STATUS_UNKNOWN_TRANSACTION;
	}

	/* Android_binder_session::Session */

	Dataspace_capability dataspace() override { return _ds.cap(); }

	void callback_sigh(Signal_context_capability sigh) override { _callback_sigh = sigh; }

	void fd_dataspace(unsigned, Dataspace_capability) override { }

	Transact_result transact(uint32_t handle, uint32_t code, uint32_t flags, uint32_t len) override
	{
		if (handle == 0) {
			if (code <= GET_SENSOR_LIST && _calls[code]++ == 0)
				log(label(), ": ", name(code), " (logged once)");
			else if (code > GET_SENSOR_LIST)
				warning(label(), ": unknown transaction ", code);
		}

		if (len > TXN_SIZE) return { STATUS_BAD_VALUE, 0 };

		AParcel *in  = Android_binder::parcel_create();
		AParcel *out = Android_binder::parcel_create();
		if (!in || !out || !Android_binder::parcel_set(in, _ds.local_addr<uint8_t>(), len)) {
			if (in)  AParcel_delete(in);
			if (out) AParcel_delete(out);
			return { STATUS_NO_MEMORY, 0 };
		}

		binder_status_t const status = handle ? _queue_reply(handle, code, in, out)
		                                      : _reply(code, in, out);

		uint32_t reply_len = 0;
		if (!(flags & FLAG_ONEWAY) && status == STATUS_OK) {
			size_t const size = Android_binder::parcel_size(out);
			if (size <= TXN_SIZE) {
				Genode::memcpy(_ds.local_addr<uint8_t>(), Android_binder::parcel_data(out), size);
				reply_len = uint32_t(size);
			}
		}
		AParcel_delete(in);
		AParcel_delete(out);
		return { status, reply_len };
	}
};


/*
 * A stream of the sensors (sensor_stream.h) as Terminal session: the events
 * and commands of vm_sensors.h, for the guest of a VMM
 */
struct Sensor_manager::Stream_session
:
	Rpc_object<Terminal::Session, Stream_session>, User, Sensor_stream::Source
{
	Stream_session(Stream_session const &) = delete;
	Stream_session &operator = (Stream_session const &) = delete;

	using Hal = Constructible<Sensor_hal>;

	Hal &_hal;

	Label const _label;

	Attached_ram_dataspace _io;

	Signal_context_capability _read_avail { };

	/* the sensors that apps use: Android's standard types */
	int32_t  _handles[Sensor_stream::MAX_SENSORS] { };
	unsigned _count = 0;

	bool _added = false;

	Sensor_stream::Stream _stream { *this };

	static bool _used(int32_t type)
	{
		return (type >= 1  && type <= 6)  || (type >= 8  && type <= 11)
		    || (type >= 14 && type <= 20) || type == 22 || type == 25
		    || type == 27 || type == 35;
	}

	int _index(int32_t handle) const
	{
		for (unsigned i = 0; i < _count; i++)
			if (_handles[i] == handle) return int(i);
		return -1;
	}

	Sensor_hal::Sensor const &_sensor(unsigned index) const {
		return *_hal->sensor(_handles[index]); }

	static vms_record _record(uint8_t const *e)
	{
		vms_record r { };
		int8_t tag = 0;
		Genode::memcpy(&tag, e + EVENT_TAG,   1);
		Genode::memcpy(&r.v, e + EVENT_VALUE, sizeof(r.v));

		/* Vec3: the status after x, y, z, not a value */
		enum { STATUS_HIGH = 3 };
		r.accuracy = STATUS_HIGH;
		if (tag == VEC3) {
			Genode::memcpy(&r.accuracy, e + EVENT_VALUE + 12, 1);
			r.v.f[3] = r.v.f[4] = r.v.f[5] = 0;
		}
		return r;
	}

	void _submit()
	{
		if (_read_avail.valid() && _stream.avail())
			Signal_transmitter(_read_avail).submit();
	}

	Stream_session(Env &env, Hal &hal, Label const &label)
	:
		_hal(hal), _label(label), _io(env.ram(), env.rm(), 4096)
	{
		log(_label, ": stream opened");
		hal_ready();
	}

	~Stream_session()
	{
		/* turns the sensors off, '_stream' is empty at its own destruction */
		_stream.close();
		if (_added) {
			_hal->remove(*this);
			_hal->poll_period_changed();
		}
		log(_label, ": stream closed");
	}

	/* the sensors are known: at the start or later */
	void hal_ready()
	{
		if (_added || !_hal.constructed() || !_hal->ready()) return;

		_hal->for_each_sensor([&] (Sensor_hal::Sensor const &s) {
			if (_used(s.type) && _count < Sensor_stream::MAX_SENSORS)
				_handles[_count++] = s.handle; });
		_hal->add(*this);
		_added = true;
		_submit();
	}

	/* Sensor_stream::Source */

	bool     ready() const override { return _added; }
	unsigned count() const override { return _count; }

	vms_sensor sensor(unsigned index) const override { return _sensor(index).info; }

	void rate_changed(unsigned index) override
	{
		_hal->update(_handles[index]);
		_hal->poll_period_changed();
	}

	bool latest(unsigned index, vms_record &record) const override
	{
		Sensor_hal::Sensor const &s = _sensor(index);
		if (!s.active || !s.last_valid) return false;
		record = _record(s.last);
		return true;
	}

	uint32_t _flushes = 0;   /* bit per sensor that waits for the HAL */

	bool flush(unsigned index) override
	{
		if (!_hal->flush(_handles[index])) return false;
		_flushes |= 1u << index;
		return true;
	}

	uint64_t now_ns() const override { return _hal->event_clock_ns(); }

	/* User */

	bool rate(int32_t handle, Rate &r) const override
	{
		int const i = _index(handle);
		return i >= 0 && _stream.rate(unsigned(i), r.period_ns, r.latency_ns);
	}

	void event(int32_t handle, uint8_t const *e) override
	{
		int const i = _index(handle);
		if (i < 0) return;
		int64_t timestamp = 0;
		Genode::memcpy(&timestamp, e + EVENT_TIMESTAMP, 8);
		_stream.event(unsigned(i), uint64_t(timestamp), _record(e));
	}

	void flushed(int32_t handle) override
	{
		int const i = _index(handle);
		if (i < 0 || !(_flushes & (1u << i))) return;
		_flushes &= ~(1u << i);
		_stream.flushed(unsigned(i));
	}

	void events_done() override { _submit(); }

	uint64_t poll_us() const override
	{
		uint64_t const ns = _stream.interval_ns();
		return ns ? ns/1000 : ~0ULL;
	}

	void log_state() const override
	{
		unsigned n = 0;
		Rate r { };
		for (unsigned i = 0; i < _count; i++) if (rate(_handles[i], r)) n++;
		log(_label, ": stream: ", n, " sensors on, ", _stream.messages(), " messages");
	}

	/* Terminal::Session */

	size_t _read(size_t n) {
		return _stream.read(_io.local_addr<void>(), min(n, _io.size())); }

	size_t _write(size_t n)
	{
		n = min(n, _io.size());
		_stream.write(_io.local_addr<void>(), n);
		_submit();
		return n;
	}

	Dataspace_capability _dataspace() { return _io.cap(); }

	Size size()  override { return { }; }
	bool avail() override { return _stream.avail(); }

	void read_avail_sigh(Signal_context_capability sigh) override
	{
		_read_avail = sigh;
		_submit();
	}

	void connected_sigh(Signal_context_capability sigh) override {
		Signal_transmitter(sigh).submit(); }

	void size_changed_sigh(Signal_context_capability) override { }

	size_t read (void *, size_t)       override { return 0; }
	size_t write(void const *, size_t) override { return 0; }
};


struct Sensor_manager::Stream_root : Root_component<Stream_session>
{
	Stream_root(Stream_root const &) = delete;
	Stream_root &operator = (Stream_root const &) = delete;

	Env &_env;

	Constructible<Sensor_hal> &_hal;

	enum { MAX_STREAMS = 4 };

	Stream_session *_streams[MAX_STREAMS] { };

	Create_result _create_session(char const *args) override
	{
		for (Stream_session *&s : _streams) {
			if (s) continue;
			s = new (md_alloc()) Stream_session(_env, _hal, label_from_args(args));
			return *s;
		}
		return Session_error::DENIED;
	}

	void _destroy_session(Stream_session &session) override
	{
		for (Stream_session *&s : _streams) if (s == &session) s = nullptr;
		Genode::destroy(md_alloc(), &session);
	}

	void hal_ready() { for (Stream_session *s : _streams) if (s) s->hal_ready(); }

	Stream_root(Env &env, Allocator &md_alloc, Constructible<Sensor_hal> &hal)
	: Root_component<Stream_session>(env.ep(), md_alloc), _env(env), _hal(hal) { }
};


struct Sensor_manager::Root : Root_component<Session_component>
{
	Env &_env;

	Constructible<Sensor_hal> &_hal;

	Create_result _create_session(char const *args) override
	{
		Session_label const label    = label_from_args(args);
		Session_label const instance = label.last_element();

		if (instance != "android.frameworks.sensorservice.ISensorManager/default") {
			warning("denied instance '", instance, "' of ", label);
			return Session_error::DENIED;
		}
		return *new (md_alloc())
			Session_component(_env, session_resources_from_args(args), label,
			                  _hal.constructed() ? &*_hal : nullptr);
	}

	Root(Env &env, Allocator &md_alloc, Constructible<Sensor_hal> &hal)
	: Root_component<Session_component>(env.ep(), md_alloc), _env(env), _hal(hal) { }
};


struct Sensor_manager::Main : Sensor_hal::Ready_handler
{
	Env &_env;

	Sliced_heap _sliced_heap { _env.ram(), _env.rm() };

	Constructible<Sensor_hal> _hal { };

	Root _root { _env, _sliced_heap, _hal };

	Stream_root _stream_root { _env, _sliced_heap, _hal };

	Attached_rom_dataspace _config { _env, "config" };

	void _announce() { _env.parent().announce(_env.ep().manage(_root)); }

	void hal_ready() override { _announce(); _stream_root.hal_ready(); }

	Main(Env &env) : _env(env)
	{
		if (_config.node().has_sub_node("sensor_hal")) {
			/* at once: a stream waits for the sensors, not its client for the session */
			_env.parent().announce(_env.ep().manage(_stream_root));
			_hal.construct(_env, *this);
		}
		else
			_announce();
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	static Sensor_manager::Main main(env);
}
