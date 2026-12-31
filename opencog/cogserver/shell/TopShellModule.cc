/*
 * TopShellModule.cc
 *
 * Shell that prints server stats.
 * Copyright (c) 2008, 2020, 2021, 2022 Linas Vepstas <linas@linas.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License v3 as
 * published by the Free Software Foundation and including the exceptions
 * at http://opencog.org/wiki/Licenses
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program; if not, write to:
 * Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <opencog/util/Logger.h>
#include <opencog/util/oc_assert.h>
#include <opencog/cogserver/atoms/CogServerNode.h>
#include <opencog/cogserver/server/Module.h>
#include <opencog/cogserver/server/Request.h>
#include <opencog/network/ConsoleSocket.h>

#include "TopShell.h"
#include "ShellModule.h"

using namespace opencog;

DEFINE_SHELL_MODULE(TopShellModule);
DECLARE_MODULE(TopShellModule);

TopShellModule::TopShellModule(const Handle& hcsn) : Module(hcsn)
{
}

void TopShellModule::init(void)
{
	CogServer* cs = CogServerNodeCast(_hcsn).get();
	cs->registerRequest(shelloutRequest::info().id, &shelloutFactory);
}

TopShellModule::~TopShellModule()
{
	CogServer* cs = CogServerNodeCast(_hcsn).get();
	cs->unregisterRequest(shelloutRequest::info().id);
}

const RequestClassInfo&
TopShellModule::shelloutRequest::info(void)
{
	static const RequestClassInfo _cci("top",
		"Print server stats continuously",
		"Usage: top [<seconds>]\n\n"
		"Show live server usage statistics. These are refreshed periodically,\n"
		"every 3 seconds by default, if the <seconds> parameter is not given.\n"
		"\nSay 'help stats' to get an explanation of what is displayed.\n\n"
		"To exit, just hit ^C (ctrl-C).\n",
		true, false);
	return _cci;
}

/**
 * Register this shell with the console.
 */
bool
TopShellModule::shelloutRequest::execute(void)
{
	ConsoleSocket *con = this->get_console();
	OC_ASSERT(con, "Invalid Request object");

	TopShell *sh = new TopShell(*CogServerNodeCast(_cogserver.getHandle()));
	sh->set_socket(con);

	if (!_parameters.empty())
	{
		std::string &arg = _parameters.front();
		double refresh = atof(arg.c_str());
		sh->set_interval(refresh);
	}

	sh->eval("foo");

	return true;
}

// The top shell is the interactive telnet REPL; it provides no
// evaluator provider — top is not served over HTTP/websocket.
EvalProvider* TopShellModule::get_eval_provider(const std::string& command)
{
	return nullptr;
}

/* ===================== END OF FILE ============================ */
