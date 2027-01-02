package("oatpp")
    set_homepage("https://oatpp.io/")
    set_description("Modern Web Framework for C++. High performance, simple API, cross platform, zero dependency.")
    set_license("Apache-2.0")

    add_urls("https://github.com/oatpp/oatpp/archive/bbf9715eb8bc3ef58686c5b1fb844de4b73ba6d0.tar.gz",
             "https://github.com/oatpp/oatpp.git")
    add_versions("1.4.0", "76993b4449345c68cc8cc5f6a1528b7230595cbdc271db1df5443abfdb8a8510")

    if is_plat("windows") then
        add_configs("shared", {description = "Build shared library.", default = false, type = "boolean", readonly = true})
        add_syslinks("ws2_32")
    end

    add_deps("cmake")

    on_load(function (package)
        package:add("includedirs", path.join("include", "oatpp-" .. package:version_str(), "oatpp"))
        package:add("linkdirs", path.join("lib", "oatpp-" .. package:version_str()))
    end)

    on_install("linux", "macosx", "windows|x64", function (package)
        local configs = {"-DOATPP_BUILD_TESTS=OFF"}
        table.insert(configs, "-DCMAKE_BUILD_TYPE=" .. (package:is_debug() and "Debug" or "Release"))
        table.insert(configs, "-DBUILD_SHARED_LIBS=" .. (package:config("shared") and "ON" or "OFF"))
        if package:is_plat("windows") then
            table.insert(configs, "-DOATPP_MSVC_LINK_STATIC_RUNTIME=" .. (package:config("vs_runtime"):startswith("MT") and "ON" or "OFF"))
        end
        import("package.tools.cmake").install(package, configs)
    end)

    on_test(function (package)
        assert(package:check_cxxsnippets({test = [[
            #include <cassert>

            #include "oatpp/encoding/Base64.hpp"
            void test() {
                oatpp::String message = "oat++ web framework";
                oatpp::String messageEncoded = "b2F0Kysgd2ViIGZyYW1ld29yaw==";
                oatpp::String encoded = oatpp::encoding::Base64::encode(message);
                assert(encoded == messageEncoded);
                oatpp::String decoded = oatpp::encoding::Base64::decode(encoded);
                assert(message == decoded);
            }
        ]]}, {configs = {languages = "cxx11"}}))
    end)
package_end()
