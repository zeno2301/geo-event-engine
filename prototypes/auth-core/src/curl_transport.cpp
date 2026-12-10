// curl_transport.cpp (WITH_INTEGRATIONS=ON)
#include "auth/sync_client.hpp"
#include <curl/curl.h>

namespace auth {

class CurlTransport : public ITransport {
public:
    int post(const std::string& url, const std::string& payload) override {
        std::string body;
        return request(url, payload, body);
    }
    int get(const std::string& url, std::string& response_body) override {
        return request(url, "", response_body);
    }
private:
    static std::size_t write_cb(void* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
        auto* out = static_cast<std::string*>(userdata);
        out->append(static_cast<char*>(ptr), size * nmemb);
        return size * nmemb;
    }
    int request(const std::string& url, const std::string& payload, std::string& body) {
        CURL* curl = curl_easy_init();
        if (!curl) return 0;
        long status = 0;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 5L);
        if (!payload.empty()) {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(payload.size()));
        }
        if (curl_easy_perform(curl) == CURLE_OK)
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(curl);
        return static_cast<int>(status);
    }
};

} // namespace auth
