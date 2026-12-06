#ifndef _NATIVE_STATE_GENODE_H_
#define _NATIVE_STATE_GENODE_H_

#include <native-state.h>
#include <base/attached_dataspace.h>
#include <base/env.h>
#include <base/log.h>
#include <gui_session/connection.h>
#include <timer_session/connection.h>

#include <EGL/eglplatform.h>

#include <options.h>

class NativeStateGenode : public NativeState
{
	private:

		Genode::Env &_env;

		struct Window : Genode_egl_window
		{
			Genode::Env        &env;
			Framebuffer::Mode   mode;
			Gui::Connection     gui { env };
			Genode::Constructible<Genode::Attached_dataspace> ds { };
			Gui::Top_level_view view { gui };

			/*
			 * The GUI server's sync, a frame shown on screen. A receiver
			 * of its own: 'flip' blocks for it in the application's code.
			 */
			Genode::Signal_receiver sync_receiver { };
			Genode::Signal_context  sync_context  { };
			Timer::Connection       timer { env };
			Genode::uint64_t        last_sync_us = 0;

			Window(Genode::Env &env, int w, int h)
			:
				env(env), mode { .area = Gui::Area(w, h), .alpha = false }
			{
				width  = w;
				height = h;
				type   = WINDOW;

				gui.buffer(mode);
				mode_change();

				gui.enqueue<Gui::Session::Command::Title>(view.id(), "glMark2");
				gui.execute();
				gui.framebuffer.sync_sigh(sync_receiver.manage(sync_context));
			}

			~Window()
			{
				gui.framebuffer.sync_sigh(Genode::Signal_context_capability());
				sync_receiver.dissolve(sync_context);
			}

			Genode::uint64_t now_us() {
				return timer.curr_time().trunc_to_plain_us().value; }

			/*
			 * Throttling as by a compositor on Linux: '--swap-mode fifo'
			 * (swap interval 1) shows one frame per sync. Otherwise frames
			 * follow without waiting while the GUI server syncs, and wait
			 * for its next sync after 100 ms without one: the screen is
			 * off or the window hidden, nothing to render for.
			 */
			void throttle(bool fifo)
			{
				if (sync_receiver.pending_signal().valid()) {
					last_sync_us = now_us();
					if (!fifo) return;
				} else if (!fifo && now_us() - last_sync_us < 100*1000)
					return;

				sync_receiver.block_for_signal();
				sync_receiver.pending_signal();
				last_sync_us = now_us();
			}

			void refresh()
			{
				gui.framebuffer.refresh({ { 0, 0 }, mode.area });
			}

			void mode_change()
			{
				//mode = gui.mode();
				//gui.buffer(mode, false);

				if (ds.constructed())
					ds.destruct();

				ds.construct(env.rm(), gui.framebuffer.dataspace());

				addr = ds->local_addr<unsigned char>();

				view.area(mode.area);
			}
		};

		Genode::Constructible<Window> _win { };

	public:

		NativeStateGenode(Genode::Env &env)
		:
		  _env(env) { }

		bool init_display() override
		{
			return true;
		}

		void* display() override
		{
			return nullptr;
		}

		bool create_window(WindowProperties const& properties) override
		{
			if (_win.constructed()) return true;

			_win.construct(_env, properties.width, properties.height);
			return true;
		}

		void* window(WindowProperties& properties) override
		{
			if (!_win.constructed()) return nullptr;

			properties.width  = _win->width;
			properties.height = _win->height;

			return &*_win;
		}

		void visible(bool v) override
		{
		}

		bool should_quit() override
		{
			return false;
		}

		void flip() override
		{
			if (!_win.constructed()) return;

			_win->refresh();
			_win->throttle(Options::swap_mode == Options::SwapModeFIFO);
		}

		static NativeStateGenode &native_state(Genode::Env *env = 0);
};

#endif /* _NATIVE_STATE_GENODE_H_ */
