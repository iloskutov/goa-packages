/*
 * \brief  Virtio GPU with virgl, the 3D commands rendered by virglrenderer
 * \author Ivan Loskutov
 * \date   2026-11-18
 *
 * The device offers VIRTIO_GPU_F_VIRGL and the capsets VIRGL and VIRGL2. A
 * render thread (a pthread) owns all GL state: it hands out surfaceless
 * GLES contexts of Mesa's EGL to virglrenderer (as Qemu's displays do) and
 * executes every command. A vCPU's queue notification only takes the
 * descriptor chains from the avail ring and wakes the thread; a vCPU signal
 * handler puts the answers into the used ring. A command with
 * VIRTIO_GPU_FLAG_FENCE is answered once virglrenderer signalled its fence.
 *
 * The scanout is read back from its resource into the GUI session's buffer
 * at RESOURCE_FLUSH (one copy). No blob resources, no context_init, no
 * cursor, no EDID.
 */

/*
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIRTIO_GPU_VIRGL_H_
#define _VIRTIO_GPU_VIRGL_H_

#include <base/semaphore.h>
#include <gui_session/connection.h>
#include <util/fifo.h>

#include <virtio_device.h>

namespace Vmm {
	class Virtio_gpu_virgl_queue;
	class Virtio_gpu_virgl_device;
}


class Vmm::Virtio_gpu_virgl_queue : public Virtio_split_queue
{
	private:

		Ring_index _used_idx {};

	public:

		using Virtio_split_queue::Virtio_split_queue;
		using Index = Descriptor_index;

		/* call 'fn(head)' for each new chain of the avail ring */
		void for_each_new(auto const &fn)
		{
			memory_barrier();
			for (Ring_index avail = _avail.current(); _cur_idx != avail; _cur_idx.inc())
				fn(_avail.get(_cur_idx));
		}

		/* walk a chain: 'fn(local range, device-writable)' */
		void for_each_buffer(Index head, auto const &fn)
		{
			Index idx = head;
			for (unsigned n = 0; n < MAX_SIZE; n++) {
				Descriptor d = _descriptors.get(idx);
				fn(_ram.to_local_range({(char *)d.address(), d.length()}),
				   Descriptor::Flags::Write::get(d.flags()) != 0);
				if (!Descriptor::Flags::Next::get(d.flags()))
					return;
				idx = Index(d.next());
			}
		}

		void complete(Index head, size_t written)
		{
			_used.add(_used_idx, head, written);
			_used_idx.inc();
			_used.write<Used_queue::Idx>(_used_idx.idx());
			memory_barrier();
		}

		bool inject_irq() { return _avail.inject_irq(); }
};


class Vmm::Virtio_gpu_virgl_device : public Virtio_device<Virtio_gpu_virgl_queue, 2>
{
	public:

		struct Renderer;  /* virglrenderer and EGL, virtio_gpu_virgl.cc */

		enum { CONTROL, CURSOR, QUEUE_COUNT };

		/*
		 * A descriptor chain, from the notification of a vCPU to its
		 * completion: the request's bytes (device-readable buffers, copied)
		 * and the device-writable buffers for the response
		 */
		struct Request : Fifo<Request>::Element
		{
			enum { MAX_WRITE = 4 };

			unsigned                        queue;
			Virtio_gpu_virgl_queue::Index   head;
			char                           *data      { nullptr };
			size_t                          data_size { 0 };
			struct { char *ptr; size_t size; } write[MAX_WRITE] { };
			unsigned                        write_count { 0 };
			size_t                          written { 0 };
			uint64_t                        fence { 0 }; /* answer after this fence */

			Request(unsigned queue, Virtio_gpu_virgl_queue::Index head)
			: queue(queue), head(head) { }

			Request(Request const &) = delete;
			Request &operator = (Request const &) = delete;
		};

	private:

		friend struct Renderer;

		enum Device_id { GPU = 16 };

		Env               &_env;
		Heap              &_heap;
		Ram               &_ram;
		Gui::Connection   &_gui;
		/*
		 * The display is as large as the GUI window unless a size is
		 * configured. A window manager tells the window's size only once
		 * the view exists: the constructor waits for it.
		 */
		Gui::Area          _size;
		size_t             _stride { 0 };   /* bytes per row of the GUI buffer */

		/*
		 * The GUI buffer holds two frames one above the other: the GPU
		 * blits a frame into the hidden one, the view is panned to it
		 * ('show_half'). The read-back without that writes the upper one.
		 */
		Dataspace_capability _fb_cap { };

		Gui::Top_level_view                 _view { _gui, Gui::Rect { { }, _size } };
		Constructible<Attached_dataspace>   _fb_ds { };

		Io_signal_handler<Virtio_gpu_virgl_device> _window_handler {
			_env.ep(), *this, &Virtio_gpu_virgl_device::_handle_window };

		void _handle_window() { }
		Gui::Area _window_area();

		/* chains to the render thread, answers back, under '_requests_mutex' */
		Genode::Mutex  _requests_mutex { };
		Fifo<Request>  _pending   { };
		Fifo<Request>  _answered  { };

		Renderer *_renderer { nullptr };

		Semaphore _pending_sem { };  /* counts the requests of '_pending' */

		Cpu::Signal_handler<Virtio_gpu_virgl_device> _answered_handler;

		/* config space: events_read, events_clear, num_scanouts, num_capsets */
		struct Config_area : Mmio_register
		{
			Register read(Address_range &range, Cpu &) override
			{
				switch (range.start()) {
				case 0x8: return 1;  /* num_scanouts */
				case 0xc: return 2;  /* num_capsets: VIRGL, VIRGL2 */
				default:  return 0;
				}
			}

			void write(Address_range &, Cpu &, Register) override { }

			Config_area(Virtio_gpu_virgl_device &dev)
			: Mmio_register("GpuConfigArea", Mmio_register::RW, 0x100, 16,
			                dev.registers()) { }
		} _config_area { *this };

		/* vCPU context: take the new chains of a queue */
		void _notify(unsigned queue) override
		{
			if (queue >= QUEUE_COUNT)
				return;

			_queue[queue]->for_each_new([&] (Virtio_gpu_virgl_queue::Index head) {

				Request &r = *new (_heap) Request(queue, head);

				/* gather the readable bytes, collect the writable buffers */
				size_t total = 0;
				_queue[queue]->for_each_buffer(head, [&] (Byte_range_ptr const &b, bool write) {
					if (!write) total += b.num_bytes; });

				r.data      = total ? (char *)_heap.alloc(total) : nullptr;
				r.data_size = total;

				size_t off = 0;
				_queue[queue]->for_each_buffer(head, [&] (Byte_range_ptr const &b, bool write) {
					if (!write) {
						memcpy(r.data + off, b.start, b.num_bytes);
						off += b.num_bytes;
					} else if (r.write_count < Request::MAX_WRITE) {
						r.write[r.write_count++] = { b.start, b.num_bytes };
					}
				});

				{
					Genode::Mutex::Guard guard(_requests_mutex);
					_pending.enqueue(r);
				}
				_pending_sem.up();
			});
		}

		/* vCPU context: answered chains into the used rings */
		void _handle_answered()
		{
			Genode::Mutex::Guard guard(_mutex);

			bool irq = false;
			for (;;) {
				Request *r = nullptr;
				{
					Genode::Mutex::Guard guard(_requests_mutex);
					_answered.dequeue([&] (Request &a) { r = &a; });
				}
				if (!r) break;

				if (_queue[r->queue].constructed()) {
					_queue[r->queue]->complete(r->head, r->written);
					irq |= _queue[r->queue]->inject_irq();
				}
				if (r->data) _heap.free(r->data, r->data_size);
				destroy(_heap, r);
			}
			if (irq)
				_buffer_notification();
		}

	public:

		Virtio_gpu_virgl_device(const char * const  name,
		                        const uint64_t      addr,
		                        const uint64_t      size,
		                        unsigned            irq,
		                        Cpu                &cpu,
		                        Space              &bus,
		                        Ram                &ram,
		                        Virtio_device_list &list,
		                        Env                &env,
		                        Heap               &heap,
		                        Gui::Connection    &gui,
		                        Gui::Area           display);

		~Virtio_gpu_virgl_device();

		Virtio_gpu_virgl_device(Virtio_gpu_virgl_device const &) = delete;
		Virtio_gpu_virgl_device &operator = (Virtio_gpu_virgl_device const &) = delete;

		/*
		 * Render thread
		 */

		/* the next request, blocks */
		Request &next_request()
		{
			_pending_sem.down();
			Request *r = nullptr;
			Genode::Mutex::Guard guard(_requests_mutex);
			_pending.dequeue([&] (Request &p) { r = &p; });
			return *r;  /* counted by the semaphore */
		}

		/* a request if one is pending, else nullptr */
		Request *try_request()
		{
			if (_pending_sem.cnt() <= 0) return nullptr;
			return &next_request();
		}

		void answer(Request &r)
		{
			{
				Genode::Mutex::Guard guard(_requests_mutex);
				_answered.enqueue(r);
			}
			Signal_transmitter(_answered_handler).submit();
		}

		/*
		 * Render thread: whether a flush of 'resource' waits in the queue
		 * (the current frame is stale then)
		 */
		bool flush_pending(uint32_t resource);

		Gui::Area area() const { return _size; }

		/* bytes per row of the GUI buffer, a multiple of 64 (GPU rendering) */
		size_t stride() const { return _stride; }

		Dataspace_capability fb_cap() const { return _fb_cap; }

		/* render thread: show the frame in half 0 (upper) or 1 */
		void show_half(int half)
		{
			int const y = half * _size.h;
			_gui.framebuffer.panning({ 0, y });
			_gui.framebuffer.refresh({ { 0, y }, _size });
		}

		/* the GUI buffer, 32 bit per pixel, blue in the lowest byte */
		Byte_range_ptr framebuffer()
		{
			return { _fb_ds->local_addr<char>(), _fb_ds->size() };
		}

		void refresh(Gui::Rect r) { _gui.framebuffer.refresh(r); }

		Ram &ram() { return _ram; }
};

#endif /* _VIRTIO_GPU_VIRGL_H_ */
