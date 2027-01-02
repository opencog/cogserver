INCLUDE(AddCxxtest)

# Test suite port assignments. Every suite owns unique ports so the
# suites can run in parallel (make check ARGS=-j8) without colliding:
#
#   NineFramingUTest     TCP 16909 (9P framing over a bare NetworkServer)
#   ShellUTest           telnet 17333
#   McpShellUTest        telnet 17334 (plus port 8081 inside one test)
#   JsonShellUTest       telnet 17335
#   PyEvalUTest          telnet 17336
#   CogServerTest (scm)  telnet 17101, 17201-17203, 17301-17303, 17401, 17402
#                        web 18181, 18281-18283, 18381-18383, 18481
#   IPv6UTest            telnet 17444
#   MCPUTest             mcp 17445, web 17446
#   ListenIPUTest        telnet 17447 (node), 17448 (default), 17449 (extra)
#   CogServerPythonTest  telnet 17550, 17552, 17560-17563; web 18581, mcp 18889
#   HttpUTest            web 18681
#   WebSocketUTest       web 18781

# Perform tests in component-dependency order, as much as possible.
IF (CXXTEST_FOUND)

	IF (HAVE_CYTHON)
		ADD_SUBDIRECTORY (cython)
	ENDIF (HAVE_CYTHON)
	IF (HAVE_MCP)
		ADD_SUBDIRECTORY (mcp)
	ENDIF (HAVE_MCP)
	ADD_SUBDIRECTORY (9p)
	ADD_SUBDIRECTORY (network)
	ADD_SUBDIRECTORY (http)
	ADD_SUBDIRECTORY (proxy)
	ADD_SUBDIRECTORY (shell)
	ADD_SUBDIRECTORY (scm)

ENDIF (CXXTEST_FOUND)
