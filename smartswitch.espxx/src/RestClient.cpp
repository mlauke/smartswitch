// MIT License
//
// Copyright (c) 2024 Marko Lauke
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
#include "RestClient.h"
#include "JsonFields.h"
#include "SmartSwitch.h"
#include "debug.h"

RestClient::RestClient() {}

// a filter of true keeps the whole document - built once on first use, only needed without a caller filter
static JsonDocument &acceptAllFilter()
{
  static JsonDocument acceptAll;
  acceptAll.set(true);
  return acceptAll;
}

// reads a body of known length byte by byte, giving up after REQUEST_TIMEOUT without data. getString() would
// wait forever while the socket looks connected, and the secure client's readBytes() ends at the first gap
static String readBody(HTTPClient &http)
{
  String body;
  int remaining = http.getSize();
  body.reserve(remaining);
  Stream *stream = http.getStreamPtr();
  unsigned long lastDataMs = millis();
  while (remaining > 0 && stream != NULL && millis() - lastDataMs < REQUEST_TIMEOUT)
  {
    int c = stream->read();
    if (c >= 0)
    {
      body += (char)c;
      remaining--;
      lastDataMs = millis();
    }
    else
    {
      delay(1);
    }
  }
  return body;
}

String RestClient::lastError()
{
  return _lastError;
}

int RestClient::lastResponseCode()
{
  return _lastResponseCode;
}

bool RestClient::get(String url, JsonDocument &doc, JsonDocument *filter,
                     const JsonField *expectedFields, uint8_t expectedFieldCount,
                     String hName, String hValue)
{

  WiFiClient *wifiClient = newWiFiClient(url);

  DEBUGF("url: '%s' - hdr: '%s' : '%s'\n", url.c_str(), hName.c_str(), hValue.c_str());

  _lastError.clear();

  bool res;
  { // http keeps a pointer to wifiClient and stops it in its destructor - it must be gone before wifiClient is deleted
    HTTPClient http;
    res = http.begin(*wifiClient, url);
    if (res)
    {
      http.setTimeout(REQUEST_TIMEOUT);
      http.setReuse(false);
      http.setFollowRedirects(followRedirects_t::HTTPC_STRICT_FOLLOW_REDIRECTS);
      http.setUserAgent(String(F("SmartSwitch - ")));
      if (hName.length() != 0 && hValue.length() != 0)
      {
        http.addHeader(hName, hValue);
      }
      http.addHeader(F("accept"), F("application/json"));
      const char *responseHeaders[] = {HEADER_TRANSFER_ENCODING};
      http.collectHeaders(responseHeaders, 1);

      markWatchdogStep(STEP_REQUEST);
      _lastResponseCode = http.GET();
      if ((res = _lastResponseCode == HTTP_CODE_OK))
      {
        // getString() loops without a deadline while the socket looks connected, a link lost mid-body
        // hangs it until the watchdog fires. plain http parses the stream, which gives up after REQUEST_TIMEOUT.
        // tls goes through readBody(): NetworkClient::readBytes() stops at the first read() < 0, which the
        // secure client returns whenever no decrypted data is ready yet. only a chunked body, which cannot be
        // parsed raw and has no known length, still needs getString() - none of the apis used sends one
        markWatchdogStep(STEP_BODY);
        bool chunked = http.header(HEADER_TRANSFER_ENCODING).equalsIgnoreCase(F("chunked"));
        DeserializationOption::Filter bodyFilter(filter == NULL ? acceptAllFilter() : *filter);
        DeserializationError error;
        if (chunked)
        {
          error = deserializeJson(doc, http.getString(), bodyFilter);
        }
        else if (isSecureUrl(url))
        {
          error = deserializeJson(doc, readBody(http), bodyFilter);
        }
        else
        {
          error = deserializeJson(doc, http.getStream(), bodyFilter);
        }
        if (error)
        {
          // no getString() for the rest of the body here - on a stalled link it would hang just the same
          _lastError.concat(String(F("json error: ")) + url + F(" - ") + error.f_str());
          DEBUGF("%s\n", _lastError.c_str());
        }
        res = error == DeserializationError::Ok;
        if (res)
        {
          char validationError[JSON_FIELD_PATH_SIZE + 32];
          if (!(res = validateJsonFields(doc.as<JsonVariantConst>(), expectedFields, expectedFieldCount, validationError, sizeof(validationError))))
          {
            _lastError.concat(String(validationError) + F(" - ") + url);
            DEBUGF("%s\n", _lastError.c_str());
          }
        }
      }
      else
      {
        _lastError.concat(url + F(" code: ") + _lastResponseCode + " " + http.errorToString(_lastResponseCode));
        DEBUGF("%s\n", _lastError.c_str());
      }
    }
    markWatchdogStep(STEP_CLOSE);
    http.end();
  }

  releaseWiFiClient(wifiClient);

  return res;
}
