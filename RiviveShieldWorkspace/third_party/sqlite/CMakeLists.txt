add_library(rivive_sqlite STATIC sqlite3.c)

target_include_directories(rivive_sqlite PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(rivive_sqlite PRIVATE
	SQLITE_THREADSAFE=1
	SQLITE_OMIT_LOAD_EXTENSION
)
set_target_properties(rivive_sqlite PROPERTIES
	C_STANDARD 99
	C_STANDARD_REQUIRED ON
	C_EXTENSIONS OFF
)
