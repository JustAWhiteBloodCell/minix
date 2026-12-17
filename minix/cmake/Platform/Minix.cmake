# The CMake platform file of MINIX-CS.
#
# The userland of MINIX-CS is NetBSD: the same ELF format, the same linker
# options and the same shared library rules. Thus the NetBSD platform file
# of CMake applies. Projects can test CMAKE_SYSTEM_NAME for "Minix".
include(Platform/NetBSD)
