#include <nano/lib/assert.hpp>
#include <nano/lib/utility.hpp>

#include <atomic>
#include <csignal>

#include <windows.h>

namespace
{
/*
 * Raises SIGINT for the first Ctrl+Break, so it interrupts the program like Ctrl+C.
 * While SIGINT has no handler that ends the process at once, as Ctrl+C does then.
 * A second one keeps its default action and ends the process at once, which leaves a way out of a shutdown that hangs.
 * Every other event keeps its default action too: a service gets one whenever a user logs off, and has to keep running.
 */
BOOL WINAPI on_console_event (DWORD event)
{
	static std::atomic<bool> raised{ false };
	if (event != CTRL_BREAK_EVENT || raised.exchange (true))
	{
		return FALSE;
	}
	std::raise (SIGINT);
	return TRUE;
}

// A parent process can start a program with Ctrl+C ignored, but never with Ctrl+Break ignored
void register_ctrl_break_handler ()
{
	auto const added = SetConsoleCtrlHandler (on_console_event, TRUE);
	debug_assert (added);
}
}

void nano::platform_setup ()
{
	register_ctrl_break_handler ();
}
