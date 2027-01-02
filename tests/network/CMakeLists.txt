LINK_LIBRARIES(
	network
	server
	${COGUTIL_LIBRARIES}
)

ADD_CXXTEST(NineFramingUTest)

# ListenIPUTest drives a full CogServerNode (via the *-listen-ip-*
# message), so it needs the server node and type libraries, and must be
# told where to find the loadable modules in the build tree.
ADD_CXXTEST(ListenIPUTest)
TARGET_LINK_LIBRARIES(ListenIPUTest
	servernode
	cogserver-types
	${ATOMSPACE_LIBRARIES}
)

# Set COGSERVER_MODULE_PATH so modules can be found in the build directory
SET(COGSERVER_TEST_MODULE_PATH
	"COGSERVER_MODULE_PATH=${PROJECT_BINARY_DIR}/opencog/cogserver/modules:${PROJECT_BINARY_DIR}/opencog/cogserver/shell")
SET_PROPERTY(TEST ListenIPUTest APPEND PROPERTY ENVIRONMENT ${COGSERVER_TEST_MODULE_PATH})
