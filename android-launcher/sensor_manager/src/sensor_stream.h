/*
 * \brief  The sensors as a byte stream (vm_sensors.h), the host side
 * \author Ivan Loskutov
 * \date   2026-12-27
 *
 * One client: the bytes it writes go to 'write', 'read' fills its buffers.
 * The events wait in a queue and become a message when the client reads, so
 * a client that reads late gets few large messages. Of a full queue, the
 * oldest event of a continuous sensor is dropped.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _SENSOR_STREAM_H_
#define _SENSOR_STREAM_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "vm_sensors.h"

namespace Sensor_stream {
	struct Source;
	class  Stream;

	enum { MAX_SENSORS = 32, MAX_EVENTS = 1024 };

	enum Mode { CONTINUOUS = 0, ON_CHANGE = 1, ONE_SHOT = 2, SPECIAL = 3 };

	/* the reporting mode in Android's sensor flags */
	static inline Mode mode(uint32_t flags) { return Mode((flags >> 1) & 7); }
}


/**
 * The sensors, by their index in the list
 */
struct Sensor_stream::Source
{
	virtual ~Source() { }

	/* whether the sensors are known, their number (up to MAX_SENSORS) */
	virtual bool     ready() const = 0;
	virtual unsigned count() const = 0;

	virtual vms_sensor sensor(unsigned index) const = 0;

	/* the stream's rate of a sensor changed ('Stream::rate') */
	virtual void rate_changed(unsigned index) = 0;

	/*
	 * The latest event of an on-change sensor that is on already, so that
	 * the hardware does not report its value to a further client
	 */
	virtual bool latest(unsigned index, vms_record &) const = 0;

	/* answered by 'Stream::flushed', false if the sensor cannot */
	virtual bool flush(unsigned index) = 0;

	/* the clock of the events */
	virtual uint64_t now_ns() const = 0;
};


class Sensor_stream::Stream
{
	private:

		Stream(Stream const &) = delete;
		Stream &operator = (Stream const &) = delete;

		Source &_source;

		struct Rate { int64_t period_ns, latency_ns; };

		Rate _rates[MAX_SENSORS] { };   /* period 0: off */

		/* the last event of a continuous sensor, when the next one is due */
		uint64_t _last_ns[MAX_SENSORS] { }, _due_ns[MAX_SENSORS] { };

		uint32_t _flags[MAX_SENSORS] { };
		int32_t  _min_delay_us[MAX_SENSORS] { };

		/* --- from the client --- */

		uint8_t _in[sizeof(vms_set)] { };   /* the largest message in use */
		size_t  _in_len = 0;
		size_t  _skip   = 0;                /* rest of a longer message */

		/* --- to the client --- */

		struct Event { uint64_t time_ns; vms_record record; };

		Event    _events[MAX_EVENTS] { };
		unsigned _first = 0, _count = 0;

		Event       &_event(unsigned i)       { return _events[(_first + i) % MAX_EVENTS]; }
		Event const &_event(unsigned i) const { return _events[(_first + i) % MAX_EVENTS]; }

		bool     _hello    = false;         /* a client is there */
		bool     _list     = false;         /* and waits for the list */
		uint32_t _sequence = 0, _dropped = 0;

		enum { PAGE = 4096,
		       LIST_SIZE = sizeof(vms_list) + MAX_SENSORS*sizeof(vms_sensor),
		       OUT_SIZE  = LIST_SIZE > PAGE ? LIST_SIZE : PAGE };

		/* the message on its way */
		uint8_t _out[OUT_SIZE] { };
		size_t  _out_len = 0, _out_pos = 0;

		static vms_hdr _hdr(vms_type type, size_t length) {
			return { VMS_MAGIC, uint16_t(type), uint32_t(length) }; }

		void _all_off()
		{
			for (unsigned i = 0; i < MAX_SENSORS; i++)
				if (_rates[i].period_ns) {
					_rates[i] = { };
					_source.rate_changed(i);
				}
		}

		void _handle_hello()
		{
			_all_off();
			_count = 0;
			_sequence = _dropped = 0;
			_hello = _list = true;
		}

		void _handle_set(vms_set const &set)
		{
			unsigned const i = set.sensor;
			if (!_hello || !_source.ready() || i >= _source.count()) return;
			if (_list) _load();   /* a client that does not wait for the list */

			Rate rate { };
			if (set.period_ns > 0) {
				rate = { set.period_ns, set.latency_ns > 0 ? set.latency_ns : 0 };
				int64_t const least = int64_t(_min_delay_us[i])*1000;
				if (rate.period_ns < least) rate.period_ns = least;
			}
			if (rate.period_ns == _rates[i].period_ns
			 && rate.latency_ns == _rates[i].latency_ns) return;

			bool const on = rate.period_ns && !_rates[i].period_ns;

			vms_record latest { };
			bool const replay = on && mode(_flags[i]) == ON_CHANGE
			                 && _source.latest(i, latest);
			_rates[i]  = rate;
			_due_ns[i] = _last_ns[i] = 0;
			_source.rate_changed(i);

			if (replay) event(i, _source.now_ns(), latest);
		}

		void _handle_flush(vms_flush const &flush)
		{
			unsigned const i = flush.sensor;
			if (!_hello || !_source.ready() || i >= _source.count()) return;

			if (!_source.flush(i)) flushed(i);
		}

		void _handle_message()
		{
			vms_hdr hdr;
			memcpy(&hdr, _in, sizeof(hdr));

			auto with = [&] (auto msg, auto const &fn) {
				if (hdr.length < sizeof(msg)) return;
				memcpy(&msg, _in, sizeof(msg));
				fn(msg); };

			switch (hdr.type) {
			case VMS_HELLO: with(vms_hello{}, [&] (vms_hello const &)   { _handle_hello(); });  break;
			case VMS_SET:   with(vms_set{},   [&] (vms_set const &m)   { _handle_set(m); });   break;
			case VMS_FLUSH: with(vms_flush{}, [&] (vms_flush const &m) { _handle_flush(m); }); break;
			default: break;
			}
		}

		void _drop_one()
		{
			unsigned at = 0;
			for (unsigned i = 0; i < _count; i++) {
				vms_record const &r = _event(i).record;
				if (!(r.flags & VMS_REC_FLUSH_COMPLETE) && mode(_flags[r.sensor]) == CONTINUOUS) {
					at = i;
					break;
				}
			}
			for (unsigned i = at; i > 0; i--) _event(i) = _event(i - 1);
			_first = (_first + 1) % MAX_EVENTS;
			_count--;
			_dropped++;
		}

		void _add(uint64_t time_ns, vms_record const &record)
		{
			if (_count == MAX_EVENTS) _drop_one();
			_event(_count++) = { time_ns, record };
		}

		/* what the stream needs of the sensors, once they are known */
		void _load()
		{
			for (unsigned i = 0; i < _source.count() && i < MAX_SENSORS; i++) {
				vms_sensor const sensor = _source.sensor(i);
				_flags[i]        = sensor.flags;
				_min_delay_us[i] = sensor.min_delay_us;
			}
		}

		void _write_list()
		{
			unsigned const n = _source.count() < MAX_SENSORS ? _source.count() : unsigned(MAX_SENSORS);

			vms_list const list { _hdr(VMS_LIST, sizeof(vms_list) + n*sizeof(vms_sensor)),
			                      n, sizeof(vms_sensor) };
			memcpy(_out, &list, sizeof(list));
			for (unsigned i = 0; i < n; i++) {
				vms_sensor sensor = _source.sensor(i);
				sensor.index = uint8_t(i);
				memcpy(_out + sizeof(list) + i*sizeof(sensor), &sensor, sizeof(sensor));
			}
			_out_len = list.hdr.length;
		}

		void _write_events()
		{
			/* as many events as fit a page and the 32 bits of their time */
			uint64_t base = ~0ULL, last = 0;
			unsigned n = 0;
			for (; n < _count && n < VMS_RECORDS_PER_4K; n++) {
				uint64_t const t = _event(n).time_ns;
				uint64_t const b = t < base ? t : base, l = t > last ? t : last;
				if (l - b > UINT32_MAX) break;
				base = b; last = l;
			}

			vms_events const head { _hdr(VMS_EVENTS, sizeof(vms_events) + n*sizeof(vms_record)),
			                        _sequence++, _dropped, _source.now_ns(), base };
			memcpy(_out, &head, sizeof(head));
			for (unsigned i = 0; i < n; i++) {
				vms_record r = _event(i).record;
				r.time_ns = uint32_t(_event(i).time_ns - base);
				memcpy(_out + sizeof(head) + i*sizeof(r), &r, sizeof(r));
			}
			_first  = (_first + n) % MAX_EVENTS;
			_count -= n;
			_out_len = head.hdr.length;
		}

		bool _list_due() const { return _list && _source.ready(); }

	public:

		Stream(Source &source) : _source(source) { }

		/**
		 * The client is gone: turn its sensors off
		 */
		void close() { _all_off(); _hello = _list = false; _count = 0; }

		/**
		 * Number of event messages since the client's HELLO
		 */
		uint32_t messages() const { return _sequence; }

		/**
		 * Bytes of the client, in pieces of any size
		 */
		void write(void const *data, size_t len)
		{
			uint8_t const *src = (uint8_t const *)data;

			while (len) {
				if (_skip) {
					size_t const n = _skip < len ? _skip : len;
					src += n; len -= n; _skip -= n;
					continue;
				}
				_in[_in_len++] = *src++; len--;

				/* the header at the start of '_in', else a byte is dropped */
				while (_in_len >= sizeof(vms_hdr)) {
					vms_hdr hdr;
					memcpy(&hdr, _in, sizeof(hdr));
					if (hdr.magic != VMS_MAGIC || hdr.length < sizeof(hdr)
					 || hdr.length > VMS_MAX_MSG) {
						memmove(_in, _in + 1, --_in_len);
						continue;
					}
					size_t const need = hdr.length < sizeof(_in) ? hdr.length : sizeof(_in);
					if (_in_len < need) break;

					_skip   = hdr.length - need;
					_in_len = 0;
					_handle_message();
				}
			}
		}

		/**
		 * Whether 'read' has data for the client
		 */
		bool avail() const {
			return _out_pos < _out_len || _list_due() || (!_list && _count); }

		/**
		 * Fill the client's buffer, with at most one message
		 */
		size_t read(void *dst, size_t len)
		{
			if (_out_pos == _out_len) {
				_out_pos = _out_len = 0;
				if (_list_due())           { _load(); _write_list(); _list = false; }
				else if (!_list && _count) { _write_events(); }
			}
			size_t const rest = _out_len - _out_pos, n = rest < len ? rest : len;
			memcpy(dst, _out + _out_pos, n);
			_out_pos += n;
			return n;
		}

		/**
		 * The rate of a sensor, false if it is off
		 */
		bool rate(unsigned index, int64_t &period_ns, int64_t &latency_ns) const
		{
			if (index >= MAX_SENSORS || !_rates[index].period_ns) return false;
			period_ns  = _rates[index].period_ns;
			latency_ns = _rates[index].latency_ns;
			return true;
		}

		/**
		 * The time between two messages that the continuous sensors allow,
		 * 0 if none is on
		 */
		uint64_t interval_ns() const
		{
			uint64_t least = 0;
			for (unsigned i = 0; i < MAX_SENSORS; i++) {
				Rate const &r = _rates[i];
				if (!r.period_ns || mode(_flags[i]) != CONTINUOUS) continue;
				uint64_t const t = uint64_t(r.period_ns > r.latency_ns ? r.period_ns : r.latency_ns);
				if (!least || t < least) least = t;
			}
			return least;
		}

		/**
		 * An event of a sensor, ignored if the client has it off
		 *
		 * A sensor that runs faster for another client is thinned out to
		 * the period of this one, on average. One that is up to 1.5 times
		 * as fast as asked for is not, it would lose an event now and then
		 * (the accelerometer has 58.6 Hz for 50 Hz).
		 */
		void event(unsigned index, uint64_t time_ns, vms_record record)
		{
			if (index >= MAX_SENSORS || !_rates[index].period_ns) return;

			if (mode(_flags[index]) == CONTINUOUS) {
				uint64_t const period = uint64_t(_rates[index].period_ns);
				uint64_t      &due    = _due_ns[index];
				bool const faster = time_ns < _last_ns[index] + period*2/3;
				_last_ns[index] = time_ns;
				if (!faster)                            due = time_ns + period;
				else if (time_ns + period/10 < due)     return;
				else                                    due += period;
			}

			record.sensor = uint8_t(index);
			record.flags  = 0;
			_add(time_ns, record);

			/* it turns itself off */
			if (mode(_flags[index]) == ONE_SHOT) {
				_rates[index] = { };
				_source.rate_changed(index);
			}
		}

		void flushed(unsigned index)
		{
			vms_record record { };
			record.sensor = uint8_t(index);
			record.flags  = VMS_REC_FLUSH_COMPLETE;
			_add(_source.now_ns(), record);
		}
};

#endif /* _SENSOR_STREAM_H_ */
