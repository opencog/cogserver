LINK_LIBRARIES(
	network
	server
	${COGUTIL_LIBRARIES}
)

ADD_CXXTEST(NineFramingUTest)
ADD_CXXTEST(ControlCharsUTest)
