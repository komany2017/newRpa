# ============================================================
# NewRpa Core Library — 编译成 NewRpaCore.dll / .lib
#
# 纯 C++20 + Win32 API，零外部网络库依赖（MinWS 自实现）
# ============================================================

# sqlite3 为 C 源码，直接编译进 NewRpaCore（用 LANGUAGE C 避免 C++20 编译问题）
set(SQLITE3_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/sqlite/sqlite3.c)
set_source_files_properties(${SQLITE3_SRC} PROPERTIES LANGUAGE C)
add_library(NewRpaCore SHARED
    ${SQLITE3_SRC}
    src/cdp/CDPSession.cpp
    src/cdp/CDPDomains.cpp
    src/ws/MinWS.cpp
    src/chrome/ChromeBrowser.cpp    # 含 ChromeLauncher 实现
    src/plugin/PluginLoader.cpp
    src/util/Config.cpp              # 含 HttpClient/ExcelWriter/Crypto
    src/util/ConfigDb.cpp            # 加密配置存储（sqlite3 + AES）
    src/util/StringUtils.cpp
    src/util/LogSetup.cpp            # 控制台 + 滚动日志文件
    src/util/SingleInstance.cpp      # 进程级单例保护（命名互斥量）
    src/util/AuditLog.cpp            # 结构化审计日志（JSON Lines）
    src/util/AlertSink.cpp           # 失败告警出口（本地文件 + Webhook）
    src/util/SlipReconcile.cpp       # 回单数量对账
    src/ocr/ChaojiyingOcr.cpp        # 超级鹰打码（公共 OCR）
    src/des/xskydes.cpp              # DES 加解密（公共 crypto）
    src/des/DesBase64.cpp            # Base64 编解码（公共 crypto）
    src/crypto/Crypto.cpp            # 公共加解密组件（Botan: AES-256-CBC PKCS7 / SHA-256）
    src/singleUsbbox/hid_box.cpp     # 单头盒子原生 HID 驱动（公共硬件层）
    src/singleUsbbox/HidKeyBoard.cpp # 硬件键盘盒子（公共硬件层）
    src/singleUsbbox/HidMouse.cpp    # 硬件鼠标盒子（公共硬件层）
    src/hid/HidInput.cpp             # 硬件输入门面（窗口/点击/输入策略，所有银行共用）
)

target_include_directories(NewRpaCore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    # singleUsbbox/*.cpp 用裸文件名 include 同目录头（HidKeyBoard.h 等）
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include/newrpa/singleUsbbox
        ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/botan/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/sqlite
)

# Botan 3.x 静态库（third_party/botan/lib/libbotan-3.a，mingw64 x86_64）
find_library(BOTAN_STATIC_LIB NAMES botan-3 botan
             PATHS ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/botan/lib
             NO_DEFAULT_PATH)
if(NOT BOTAN_STATIC_LIB)
    message(FATAL_ERROR "Botan static lib not found in third_party/botan/lib")
endif()
message(STATUS "Botan static: ${BOTAN_STATIC_LIB}")

# Botan 3.x 头文件要求 C++20；工程根 CMakeLists.txt 已全局 CMAKE_CXX_STANDARD 20，
# 无需再对 Crypto.cpp 单独升标准（保留 find_library 结果供链接）。

target_compile_definitions(NewRpaCore
    PRIVATE NEWRPA_BUILD SQLITE_THREADSAFE=1 SQLITE_DQS=0
    PUBLIC  NEWRPA_USE_DLL
)

target_link_libraries(NewRpaCore
    PUBLIC
        nlohmann_json::nlohmann_json
        httplib::httplib
        spdlog::spdlog
)

if(WIN32)
    target_link_libraries(NewRpaCore PRIVATE ws2_32 mswsock iphlpapi ${BOTAN_STATIC_LIB})
    if(MINGW)
        # MinGW 下 CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS 不生效，必须显式导出
        target_link_options(NewRpaCore PRIVATE
            -static-libgcc -static-libstdc++
            -Wl,--export-all-symbols
        )
    endif()
endif()

# 插件接口头文件（单独的 INTERFACE 目标，插件只要链接这个）
add_library(NewRpaPluginApi INTERFACE)
target_include_directories(NewRpaPluginApi INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(NewRpaPluginApi INTERFACE nlohmann_json::nlohmann_json)

install(TARGETS NewRpaCore NewRpaPluginApi EXPORT NewRpaTargets
        RUNTIME DESTINATION bin
        LIBRARY DESTINATION bin
        ARCHIVE DESTINATION lib
)
install(DIRECTORY include/ DESTINATION include)
