cmake_minimum_required(VERSION 3.16)

find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

option(LOGI_ENABLE_THEKOGANS_PACKET "Build thekogans packet wrapper target" OFF)
set(THEKOGANS_UTIL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/util")
set(THEKOGANS_STREAM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/stream")
set(THEKOGANS_CRYPTO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/crypto")
set(THEKOGANS_PACKET_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/packet")

set(thekogans_common_compile_definitions
    THEKOGANS_UTIL_HAVE_MMAP
)

set(thekogans_debug_compile_definitions
    $<$<CONFIG:Debug>:THEKOGANS_UTIL_CONFIG_Debug>
    $<$<CONFIG:Debug>:THEKOGANS_STREAM_CONFIG_Debug>
    $<$<CONFIG:Debug>:THEKOGANS_CRYPTO_CONFIG_Debug>
    $<$<CONFIG:Debug>:THEKOGANS_PACKET_CONFIG_Debug>
)

set(thekogans_util_sources
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/boost/atomic/lockpool.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/pugixml/pugixml.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/adler32.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/compress.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/crc32.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/deflate.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/gzclose.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/gzlib.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/gzread.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/gzwrite.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/infback.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/inffast.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/inflate.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/inftrees.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/trees.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/uncompr.c"
    "${THEKOGANS_UTIL_ROOT}/src/3rdparty/zlib/zutil.c"
    "${THEKOGANS_UTIL_ROOT}/src/AlignedAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Allocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Barrier.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Base64.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/BitSet.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/BlockAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Buffer.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/ChildProcess.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/CommandLineOptions.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Condition.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Config.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Console.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/ConsoleLogger.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/CPU.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/CRC32.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/DefaultAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Directory.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/DynamicCreatable.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/DynamicLibrary.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Event.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Exception.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/File.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/FileLogger.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Fraction.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/GUID.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Hash.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Heap.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/HRTimer.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/HRTimerMgr.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/JobQueue.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/JobQueuePool.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/JSON.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Logger.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/LoggerMgr.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/MD5.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/MemoryLogger.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/MimeTypeMapper.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Mutex.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/NullAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/NullLock.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/NullLogger.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Path.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Pipeline.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/PipelinePool.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Plugins.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Point.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/RandomSeekSerializer.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/RandomSource.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Rectangle.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/RefCounted.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/RunLoop.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/RunLoopScheduler.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/RWLock.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Scheduler.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SecureAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Semaphore.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Serializable.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SerializableHeader.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SerializableString.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SerializableValues.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Serializer.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SHA1.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SHA2.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SHA2_224_256.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SHA2_384_512.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SHA3.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SharedAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SharedObject.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SizeT.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SpinLock.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SpinRWLock.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/StdAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/StringUtils.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/SystemInfo.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Thread.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/ThreadRunLoop.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Timer.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TimeSpec.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFile.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileBTree.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileBTreeAllocator.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileBTreeAllocatorBTree.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileBTreeKeys.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileBTreeRegistry.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileObject.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileRange.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/TransactedFileRegistry.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/ValueParser.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Variant.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Vectorizer.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/Version.cpp"
    "${THEKOGANS_UTIL_ROOT}/src/XMLUtils.cpp"
)

add_library(thekogans_util STATIC ${thekogans_util_sources})
set_target_properties(thekogans_util PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS OFF
)
target_compile_options(thekogans_util PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-multichar>
)
target_compile_definitions(thekogans_util
    PUBLIC
    ${thekogans_common_compile_definitions}
    THEKOGANS_UTIL_TYPE_Static
    THEKOGANS_UTIL_TRANSACTED_FILE_ALLOCATOR_BLOCK_USE_MAGIC
    THEKOGANS_UTIL_MAJOR_VERSION=0
    THEKOGANS_UTIL_MINOR_VERSION=37
    THEKOGANS_UTIL_PATCH_VERSION=1
    THEKOGANS_UTIL_VERSION=0x00002501
    ${thekogans_debug_compile_definitions}
    PRIVATE
    _LIB_THEKOGANS_UTIL_BUILD
)
target_include_directories(thekogans_util
    PUBLIC
    "$<BUILD_INTERFACE:${THEKOGANS_UTIL_ROOT}/include>"
    "$<BUILD_INTERFACE:${THEKOGANS_UTIL_ROOT}/include/3rdparty>"
    "$<BUILD_INTERFACE:${THEKOGANS_UTIL_ROOT}/include/3rdparty/private>"
    "$<BUILD_INTERFACE:${THEKOGANS_UTIL_ROOT}/include/3rdparty/private/zlib>"
    PRIVATE
    "${THEKOGANS_UTIL_ROOT}/src"
)
target_link_libraries(thekogans_util
    PUBLIC
    Threads::Threads
    ${CMAKE_DL_LIBS}
)

set(thekogans_stream_sources
    "${THEKOGANS_STREAM_ROOT}/src/Address.cpp"
    "${THEKOGANS_STREAM_ROOT}/src/Overlapped.cpp"
    "${THEKOGANS_STREAM_ROOT}/src/Pipe.cpp"
    "${THEKOGANS_STREAM_ROOT}/src/Socket.cpp"
    "${THEKOGANS_STREAM_ROOT}/src/Stream.cpp"
    "${THEKOGANS_STREAM_ROOT}/src/TCPSocket.cpp"
    "${THEKOGANS_STREAM_ROOT}/src/UDPSocket.cpp"
    "${THEKOGANS_STREAM_ROOT}/src/Version.cpp"
)

add_library(thekogans_stream STATIC ${thekogans_stream_sources})
set_target_properties(thekogans_stream PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS OFF
)
target_compile_options(thekogans_stream PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-multichar>
)
target_compile_definitions(thekogans_stream
    PUBLIC
    THEKOGANS_STREAM_TYPE_Static
    THEKOGANS_STREAM_MAJOR_VERSION=0
    THEKOGANS_STREAM_MINOR_VERSION=14
    THEKOGANS_STREAM_PATCH_VERSION=0
    THEKOGANS_STREAM_VERSION=0x00000e00
    ${thekogans_debug_compile_definitions}
    PRIVATE
    _LIB_THEKOGANS_STREAM_BUILD
)
target_include_directories(thekogans_stream
    PUBLIC
    "$<BUILD_INTERFACE:${THEKOGANS_STREAM_ROOT}/include>"
)
target_link_libraries(thekogans_stream
    PUBLIC
    thekogans_util
)

set(thekogans_crypto_sources
    "${THEKOGANS_CRYPTO_ROOT}/src/3rdparty/crypt_blowfish/crypt_blowfish.c"
    "${THEKOGANS_CRYPTO_ROOT}/src/3rdparty/fastpbkdf2/fastpbkdf2.c"
    "${THEKOGANS_CRYPTO_ROOT}/src/AsymmetricKey.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Authenticator.cpp"
    # Upstream bcrypt.cpp excluded — its CheckPassword() call to
    # crypto::TimeInsensitiveCompare is ambiguous with
    # util::TimeInsensitiveCompare (thekogans bug).  We compile a
    # no-op stub from cmake_includes/ instead.  See root CMakeLists.txt
    # for details.  The submodule working tree is never modified.
    "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake_includes/thekogans/crypto/src/bcrypt.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Cipher.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/CipherSuite.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/CMAC.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Curve25519.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Decryptor.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/DH.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/DHEKeyExchange.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/DSA.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/EC.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Ed25519AsymmetricKey.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Ed25519Params.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Ed25519Signer.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Ed25519Verifier.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Encryptor.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/FrameHeader.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/HMAC.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/ID.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/KeyExchange.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/KeyRing.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/MAC.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/MessageDigest.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLAllocator.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLAsymmetricKey.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLException.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLInit.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLParams.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLSigner.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLUtils.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/OpenSSLVerifier.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Params.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/RSA.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/RSAKeyExchange.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Serializable.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Signer.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Stats.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/SymmetricKey.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/SystemCACertificates.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Verifier.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/Version.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/X25519AsymmetricKey.cpp"
    "${THEKOGANS_CRYPTO_ROOT}/src/X25519Params.cpp"
)

add_library(thekogans_crypto STATIC ${thekogans_crypto_sources})
set_target_properties(thekogans_crypto PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS OFF
)
target_compile_options(thekogans_crypto PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-multichar>
)
target_compile_definitions(thekogans_crypto
    PUBLIC
    THEKOGANS_CRYPTO_TYPE_Static
    THEKOGANS_CRYPTO_MAJOR_VERSION=0
    THEKOGANS_CRYPTO_MINOR_VERSION=12
    THEKOGANS_CRYPTO_PATCH_VERSION=0
    THEKOGANS_CRYPTO_VERSION=0x00000c00
    ${thekogans_debug_compile_definitions}
    PRIVATE
    _LIB_THEKOGANS_CRYPTO_BUILD
)
target_include_directories(thekogans_crypto
    PUBLIC
    "$<BUILD_INTERFACE:${THEKOGANS_CRYPTO_ROOT}/include>"
    "$<BUILD_INTERFACE:${THEKOGANS_CRYPTO_ROOT}/include/3rdparty/private>"
)
target_link_libraries(thekogans_crypto
    PUBLIC
    thekogans_util
    OpenSSL::Crypto
    OpenSSL::SSL
)

add_library(thekogans::util ALIAS thekogans_util)
add_library(thekogans::stream ALIAS thekogans_stream)
add_library(thekogans::crypto ALIAS thekogans_crypto)

if(LOGI_ENABLE_THEKOGANS_PACKET)
    set(thekogans_packet_sources
        "${THEKOGANS_PACKET_ROOT}/src/ClientKeyExchangePacket.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/FragmentPacketPacketFilter.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/FrameParser.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/Packet.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/PacketFragmentPacket.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/Packets.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/ReassemblePacketFragmentsPacketFilter.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/ServerKeyExchangePacket.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/Session.cpp"
        "${THEKOGANS_PACKET_ROOT}/src/Version.cpp"
    )

    add_library(thekogans_packet STATIC ${thekogans_packet_sources})
    set_target_properties(thekogans_packet PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS OFF
    )
    target_compile_options(thekogans_packet PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-fpermissive>
        $<$<COMPILE_LANGUAGE:CXX>:-Wno-multichar>
    )
    target_compile_definitions(thekogans_packet
        PUBLIC
        THEKOGANS_PACKET_TYPE_Static
        THEKOGANS_PACKET_MAJOR_VERSION=0
        THEKOGANS_PACKET_MINOR_VERSION=4
        THEKOGANS_PACKET_PATCH_VERSION=0
        THEKOGANS_PACKET_VERSION=0x00000400
        ${thekogans_debug_compile_definitions}
        PRIVATE
        _LIB_THEKOGANS_PACKET_BUILD
    )
    target_include_directories(thekogans_packet
        PUBLIC
        "$<BUILD_INTERFACE:${THEKOGANS_PACKET_ROOT}/include>"
    )
    target_link_libraries(thekogans_packet
        PUBLIC
        thekogans_util
        thekogans_stream
        thekogans_crypto
    )

    add_library(thekogans::packet ALIAS thekogans_packet)
endif()
