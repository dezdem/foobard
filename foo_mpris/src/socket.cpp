// Copyright (c) 2023 Ally Sommers
// This code is licensed under the BSD 3-Clause License. A copy of this license
// is included in the repository.

#include "socket.hpp"

#include "defines.hpp"
#include "ubjson/ubjson.h"

#include <WinSock2.h>
#include <afunix.h>
#include <cstring>
#include <helpers/foobar2000+atl.h>
#include <inttypes.h>
#include <stdint.h>

// #include <album_art.h>
#include "foobar2000/SDK/album_art.h"
#include <cctype>
#include <string>
#include <windows.h>
#include <cstdio>
#include "../libPPUI/win32_utility.h"
#include "foobar2000/SDK/hasher_md5.h"
#include <fstream>

static std::string cacheArtwork(album_art_data::ptr data);

SOCKET MPRIS::sock = 0;
SOCKET MPRIS::eventSock = INVALID_SOCKET;
sockaddr_un MPRIS::sockAddress = { AF_UNIX };
bool MPRIS::shouldExit = false;

void MPRIS::initStatic()
{
    if (!sock)
    {
        sock = socket(AF_UNIX, SOCK_STREAM, 0);

        // Determine if we're running under Wine
        static const char *(CDECL * pwine_get_version)(void) = NULL;
        HMODULE hntdll = GetModuleHandleA("ntdll.dll");
        if (hntdll)
            pwine_get_version = (const char *(*)())GetProcAddress(hntdll, "wine_get_version");

        if (pwine_get_version != NULL)
            strcpy(sockAddress.sun_path, "Z:\\tmp\\foo_mpris.sock");
        else
        {
            if (strlen(getenv("TEMP")) > sizeof(sockAddress.sun_path) - strlen("\\foo_mpris.sock"))
            {
                LOG("TEMP directory too long, defaulting socket path to \"C:\\tmp\\foo_mpris.sock\"");
                strcpy(sockAddress.sun_path, "C:\\tmp\\foo_mpris.sock");
            }
            else
            {
                strcpy(sockAddress.sun_path, getenv("TEMP"));
                strcat(sockAddress.sun_path, "\\foo_mpris.sock");
            }
        }
    }
}

MPRIS::MPRIS() {}

// Notification bytes are intentionally sent on a separate socket: the main
// socket is a strict request/reply protocol and must not receive unsolicited data.
namespace
{
    constexpr char EVENT_METADATA = 0x01;
    constexpr char EVENT_PLAYBACK_STATUS = 0x02;
    constexpr char EVENT_VOLUME = 0x04;

    void notifyDaemon(char event)
    {
        const SOCKET s = MPRIS::eventSock;
        if (s != INVALID_SOCKET)
            send(s, &event, 1, 0);
    }

    DWORD WINAPI delayedMetadataNotify(LPVOID)
    {
        // foobar2000 may publish the new track before its album-art manager
        // has switched to the new image. Re-notify after it settles so MPRIS
        // clients refresh artwork without requiring a widget click.
        Sleep(250);
        notifyDaemon(EVENT_METADATA);
        return 0;
    }
}

void MPRIS::on_playback_new_track(metadb_handle_ptr p_track)
{
    notifyDaemon(EVENT_METADATA | EVENT_PLAYBACK_STATUS);
    HANDLE thread = CreateThread(nullptr, 0, delayedMetadataNotify, nullptr, 0, nullptr);
    if (thread)
        CloseHandle(thread);
}
void MPRIS::on_playback_starting(play_control::t_track_command p_command, bool p_paused)
{
    notifyDaemon(EVENT_PLAYBACK_STATUS);
}
void MPRIS::on_playback_stop(play_control::t_stop_reason p_reason)
{
    notifyDaemon(EVENT_METADATA | EVENT_PLAYBACK_STATUS);
}
void MPRIS::on_playback_seek(double p_time) {}
void MPRIS::on_playback_pause(bool p_state)
{
    notifyDaemon(EVENT_PLAYBACK_STATUS);
}
void MPRIS::on_playback_edited(metadb_handle_ptr p_track)
{
    notifyDaemon(EVENT_METADATA);
}
void MPRIS::on_playback_dynamic_info(const file_info &p_info)
{
    notifyDaemon(EVENT_METADATA);
}
void MPRIS::on_playback_dynamic_info_track(const file_info &p_info)
{
    notifyDaemon(EVENT_METADATA);
}
void MPRIS::on_playback_time(double p_time) {}
void MPRIS::on_volume_change(float p_new_val)
{
    notifyDaemon(EVENT_VOLUME);
}

DWORD __stdcall MPRIS::connectToServer(LPVOID ptr)
{
    int err;
    sock = socket(AF_UNIX, SOCK_STREAM, 0);
    while (!shouldExit)
    {
        if ((err = connect(sock, (sockaddr *)&sockAddress, sizeof(sockAddress))))
        {
            Sleep(1000);
            continue;
        };

        char buf[] = "{i\x07commandSi\x05hello}";
        send(sock, buf, sizeof(buf) - 1, 0);
        CreateThread(NULL, 0, watchSocket, NULL, 0, NULL);

        // The daemon listens on a separate channel for playback-change events.
        // Retry briefly because it may still be accepting the command socket.
        while (!shouldExit)
        {
            SOCKET eventSockCandidate = socket(AF_UNIX, SOCK_STREAM, 0);
            if (eventSockCandidate == INVALID_SOCKET)
                break;

            sockaddr_un eventAddress = { AF_UNIX };
            strcpy(eventAddress.sun_path, "Z:\\tmp\\foo_mpris_events.sock");
            if (connect(eventSockCandidate, (sockaddr *)&eventAddress, sizeof(eventAddress)) == 0)
            {
                MPRIS::eventSock = eventSockCandidate;
                break;
            }

            closesocket(eventSockCandidate);
            Sleep(250);
        }

        LOG("Connected to socket");
        break;
    }

    return 0;
}

static std::string makeTrackId(metadb_handle_ptr track)
{
    if (track.is_empty())
        return "/";

    const char *path = track->get_path();
    const auto subsong = track->get_subsong_index();

    std::string key = path ? path : "";
    key += '\n';
    key += std::to_string(subsong);

    auto hasher = hasher_md5::get();
    auto hash = hasher->process_single_string(key.c_str());

    return "/" + std::string(hash.asString().c_str());
}

DWORD __stdcall MPRIS::watchSocket(LPVOID ptr)
{
    titleformat_object::ptr albumFormat;
    titleformat_compiler::get()->compile_safe(albumFormat, "%album%");

    titleformat_object::ptr albumArtistFormat;
    titleformat_compiler::get()->compile_safe(albumArtistFormat, "%album artist%");

    // Reuse the previous artwork URL for consecutive tracks from the same
    // album, avoiding another album-art lookup and byte hash on each track.
    std::string cachedAlbumKey;
    std::string cachedAlbumArtUrl;

    titleformat_object::ptr artistCountFormat;
    titleformat_compiler::get()->compile_safe(artistCountFormat, "$meta_num(artist)");

    titleformat_object::ptr dateFormat;
    titleformat_compiler::get()->compile_safe(dateFormat, "$meta(date, 0)");

    titleformat_object::ptr titleFormat;
    titleformat_compiler::get()->compile_safe(titleFormat, "%title%");

    titleformat_object::ptr trackNumberFormat;
    titleformat_compiler::get()->compile_safe(trackNumberFormat, "%track number%");

    abort_callback_impl abortCallback {};

    {
        int const timeout = 1000;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (char const *)&timeout, sizeof(timeout));
    }

    struct pollfd fds = { sock, POLLRDNORM };
    int constexpr CHUNK_SIZE = 256;

    while (!shouldExit)
    {
        if (WSAPoll(&fds, 1, 50))
        {
            size_t input_len = CHUNK_SIZE;
            char *input = (char *)malloc(CHUNK_SIZE);
            size_t received_length = recv(sock, input, CHUNK_SIZE, 0);
            if (received_length == SOCKET_ERROR || received_length == 0)
            {
                free(input);
                CreateThread(NULL, 0, connectToServer, NULL, 0, NULL);
                break;
            }

            while (input[input_len] == '!')
            {
                char *tmp = (char *)realloc(input, input_len += CHUNK_SIZE);
                if (!tmp)
                {
                    LOG("Failed to allocate enough memory to hold the received packet!");
                    free(input);
                    continue;
                }

                input = tmp;
                received_length += recv(sock, input + (input_len - CHUNK_SIZE), CHUNK_SIZE, 0);
            }

            if (!received_length)
            {
                free(input);
                continue;
            }

            if (!memcmp(input, "{i\x04pingN}", received_length))
            {
                send(sock, "{i\x04pingN}", 9, 0);
                free(input);
                continue;
            }

            LOG("Parsing %d bytes...", (int)received_length);
            ubjson_ctx ctx;
            ubjson_ctx_init(&ctx, input, received_length);
            free(input);

            if (!ubjson_ctx_parse(&ctx))
            {
                LOG("Failed to parse received packet!");
                ubjson_ctx_free(&ctx);
                continue;
            }

            char *command_buf;
            char command[32];
            ubjson_ctx_read_kv_pair(&ctx, NULL, &command_buf, UBJSON_TYPE_STRING);
            if (strlen(command_buf) + 1 > sizeof(command))
            {
                ubjson_ctx_free(&ctx);
                free(command_buf);
                continue;
            }
            strcpy(command, command_buf);
            free(command_buf);

#define MPRIS_COMMAND(cmd, str, call)      \
    if (!strcmp(cmd, str))                 \
    {                                      \
        fb2k::inMainThread([&] { call; }); \
        ubjson_ctx_free(&ctx);             \
        continue;                          \
    }
            MPRIS_COMMAND(command, "pause", playback_control::get()->pause(true));
            MPRIS_COMMAND(command, "play", playback_control::get()->play_or_unpause());
            MPRIS_COMMAND(command, "playpause", playback_control::get()->play_or_pause());
            MPRIS_COMMAND(command, "next", playback_control::get()->next());
            MPRIS_COMMAND(command, "previous", playback_control::get()->previous());
            MPRIS_COMMAND(command, "stop", playback_control::get()->stop());
#undef MPRIS_COMMAND

            if (!strcmp(command, "playbackstatus"))
            {
                ubjson_ctx send_ctx;
                ubjson_ctx_init(&send_ctx, NULL, 0);
                ubjson_ctx_create_object(&send_ctx);

                fb2k::inMainThreadSynchronous(
                    [&] {
                        if (playback_control::get()->is_playing())
                        {
                            if (playback_control::get()->is_paused())
                            {
                                ubjson_ctx_add_kv_pair_string(&send_ctx, "status", "Paused");
                            }
                            else
                            {
                                ubjson_ctx_add_kv_pair_string(&send_ctx, "status", "Playing");
                            }
                        }
                        else
                            ubjson_ctx_add_kv_pair_string(&send_ctx, "status", "Stopped");
                    },
                    abortCallback);

                ubjson_ctx_render_creation(&send_ctx);
                send(sock, send_ctx.render_buf, send_ctx.render_index, 0);
                ubjson_ctx_free(&ctx);
                ubjson_ctx_free(&send_ctx);
                continue;
            }

            if (!strcmp(command, "metadata"))
            {
                ubjson_ctx send_ctx;
                ubjson_ctx_init(&send_ctx, NULL, 0);
                ubjson_ctx_create_object(&send_ctx);

                metadb_handle_ptr p_track;

                bool is_playback;
                fb2k::inMainThreadSynchronous([&] { is_playback = playback_control::get()->get_now_playing(p_track); }, abortCallback);
                if (!is_playback)
                {
                    ubjson_ctx_add_kv_pair_string(&send_ctx, "id", "/");
                    ubjson_ctx_render_creation(&send_ctx);
                    send(sock, send_ctx.render_buf, send_ctx.render_index, 0);
                    ubjson_ctx_free(&ctx);
                    ubjson_ctx_free(&send_ctx);
                    continue;
                }

                fb2k::inMainThreadSynchronous(
                    [&] {
                        pfc::string p_out {};

                        const std::string trackId = makeTrackId(p_track);
                        ubjson_ctx_add_kv_pair_string(&send_ctx, "id", trackId.c_str());
                        ubjson_ctx_add_kv_pair_int64(&send_ctx, "length", (int64_t)(p_track->get_length() * USEC_PER_SEC));

                        p_track->format_title(NULL, p_out, albumFormat, NULL);
                        const std::string albumName = p_out.c_str();
                        p_track->format_title(NULL, p_out, albumArtistFormat, NULL);
                        const std::string albumArtist = p_out.c_str();
                        const std::string albumKey = albumArtist.empty() || albumName.empty()
                            ? std::string() : albumArtist + "\n" + albumName;

                        std::string artUrl;
                        if (!albumKey.empty() && albumKey == cachedAlbumKey &&
                            !cachedAlbumArtUrl.empty())
                        {
                            artUrl = cachedAlbumArtUrl;
                        }
                        else
                        {
                            try
                            {
                                auto artInfo =
                                    now_playing_album_art_notify_manager_v2::get()->current_v2();

                                if (artInfo.is_valid())
                                    artUrl = cacheArtwork(artInfo.data);
                            }
                            catch (...)
                            {
                                // Artwork is optional; don't break metadata if it fails.
                            }

                            // Do not cache empty results: artwork can become available
                            // shortly after the playback-new-track callback.
                            if (!albumKey.empty() && !artUrl.empty())
                            {
                                cachedAlbumKey = albumKey;
                                cachedAlbumArtUrl = artUrl;
                            }
                        }

                        ubjson_ctx_add_kv_pair_string(
                            &send_ctx, "artUrl", artUrl.c_str());
                        ubjson_ctx_add_kv_pair_string(&send_ctx, "album", albumName.c_str());

                        ubjson_ctx_add_kv_pair_array(&send_ctx, "artist");
                        ubjson_ctx_enter_collection(&send_ctx);
                        p_track->format_title(NULL, p_out, artistCountFormat, NULL);
                        int artist_count = atoi(p_out.c_str());
                        for (int i = 0; i < artist_count; i++)
                        {
                            char *formatString = (char *)malloc(snprintf(NULL, 0, "$meta(artist,%d)", i) + 1);
                            sprintf(formatString, "$meta(artist,%d)", i);
                            titleformat_object::ptr artistFormat;
                            titleformat_compiler::get()->compile_safe(artistFormat, formatString);
                            p_track->format_title(NULL, p_out, artistFormat, NULL);
                            ubjson_ctx_add_string(&send_ctx, p_out.c_str());
                            free(formatString);
                        }
                        ubjson_ctx_exit_collection(&send_ctx);

                        p_track->format_title(NULL, p_out, dateFormat, NULL);
                        ubjson_ctx_add_kv_pair_string(&send_ctx, "date", p_out.c_str());
                        p_track->format_title(NULL, p_out, titleFormat, NULL);
                        ubjson_ctx_add_kv_pair_string(&send_ctx, "title", p_out.c_str());
                        p_track->format_title(NULL, p_out, trackNumberFormat, NULL);
                        ubjson_ctx_add_kv_pair_int32(&send_ctx, "track_number", atoi(p_out.c_str()));
                    },
                    abortCallback);
                ubjson_ctx_render_creation(&send_ctx);
                send(sock, send_ctx.render_buf, send_ctx.render_index, 0);
                ubjson_ctx_free(&ctx);
                ubjson_ctx_free(&send_ctx);
                continue;
            }

            if (!strcmp(command, "volume"))
            {
                ubjson_ctx send_ctx;
                ubjson_ctx_init(&send_ctx, NULL, 0);
                ubjson_ctx_create_object(&send_ctx);

                fb2k::inMainThreadSynchronous(
                    [&] {
                        const float volumeDb = playback_control::get()->get_volume();
                        const int64_t volumeDbMilli =
                            static_cast<int64_t>(volumeDb * 1000.0f);

                        std::ofstream volumeLog(
                            "Z:\\tmp\\foo_mpris_volume.log", std::ios::app);
                        volumeLog << "get_volume() = " << volumeDb
                                  << " dB; encoded = " << volumeDbMilli
                                  << " milli-dB\n";
                        ubjson_ctx_add_kv_pair_int64(
                            &send_ctx, "volume_db_milli", volumeDbMilli);
                    },
                    abortCallback);

                ubjson_ctx_render_creation(&send_ctx);
                send(sock, send_ctx.render_buf, send_ctx.render_index, 0);
                ubjson_ctx_free(&ctx);
                ubjson_ctx_free(&send_ctx);
                continue;
            }

            if (!strcmp(command, "position"))
            {
                ubjson_ctx send_ctx;
                ubjson_ctx_init(&send_ctx, NULL, 0);
                ubjson_ctx_create_object(&send_ctx);

                fb2k::inMainThreadSynchronous(
                    [&] {
                        ubjson_ctx_add_kv_pair_int64(&send_ctx,
                                                     "position",
                                                     (int64_t)(playback_control::get()->playback_get_position() * USEC_PER_SEC));
                    },
                    abortCallback);

                ubjson_ctx_render_creation(&send_ctx);
                send(sock, send_ctx.render_buf, send_ctx.render_index, 0);
                ubjson_ctx_free(&ctx);
                ubjson_ctx_free(&send_ctx);
                continue;
            }

            if (!ubjson_ctx_next_value(&ctx))
            {
                LOG("Invalid parameter count for command '%s'!", command);
                ubjson_ctx_free(&ctx);
                continue;
            }

            if (!strcmp(command, "seek"))
            {
                char *key;
                int64_t offset;
                ubjson_ctx_read_kv_pair(&ctx, &key, &offset, UBJSON_TYPE_INT64);
                if (strcmp(key, std::string { "offset" }.c_str()))
                {
                    LOG("Invalid parameter '%s' for command '%s'!", key, command);
                    free(key);
                    ubjson_ctx_free(&ctx);
                    continue;
                }

                LOG("Seeking by %" PRId64, offset);
                fb2k::inMainThread([&] { playback_control::get()->playback_seek_delta((double)offset / USEC_PER_SEC); });
                ubjson_ctx_free(&ctx);
                free(key);
            }

            if (!strcmp(command, "setvolume"))
            {
                char *key = NULL;
                int64_t volumeDbMilli = 0;
                ubjson_ctx_read_kv_pair(&ctx, &key, &volumeDbMilli, UBJSON_TYPE_INT64);
                if (!key || strcmp(key, "volume_db_milli"))
                {
                    LOG("Invalid volume parameter for command '%s'", command);
                    free(key);
                    ubjson_ctx_free(&ctx);
                    continue;
                }

                free(key);
                const float volumeDb = static_cast<float>(volumeDbMilli) / 1000.0f;
                fb2k::inMainThread([volumeDb] {
                    playback_control::get()->set_volume(volumeDb);
                });
                ubjson_ctx_free(&ctx);
                continue;
            }

            if (!strcmp(command, "setposition"))
            {
                char *key;
                char *track_id;
                int64_t offset;
                ubjson_ctx_read_kv_pair(&ctx, &key, &track_id, UBJSON_TYPE_STRING);
                if (strcmp(key, "track_id"))
                {
                    LOG("Invalid parameter '%s' for command '%s'!", key, command);
                    ubjson_ctx_free(&ctx);
                    free(key);
                    continue;
                }
                free(key);
                ubjson_ctx_next_value(&ctx);
                ubjson_ctx_read_kv_pair(&ctx, &key, &offset, UBJSON_TYPE_INT64);
                if (strcmp(key, "offset"))
                {
                    LOG("Invalid parameter '%s' for command '%s'!", key, command);
                    ubjson_ctx_free(&ctx);
                    free(key);
                    continue;
                }
                free(key);
                LOG("seeking to %d", offset);
                fb2k::inMainThreadSynchronous(
                    [&] {
                        metadb_handle_ptr p_track;
                        pfc::string p_out {};

                        playback_control::get()->get_now_playing(p_track);
                        if (playback_control::get()->get_now_playing(p_track))
                        {
                            const std::string currentId = makeTrackId(p_track);

                            if (currentId != track_id)
                            {
                                LOG("Tried to seek in non-current track ('%s' != '%s')",
                                    track_id, currentId.c_str());
                                return;
                            }
                        }
                        else
                        {
                            LOG("SetPosition received while no track is playing");
                            return;
                        }

                        playback_control::get()->playback_seek((double)offset / USEC_PER_SEC);
                    },
                    abortCallback);

                free(track_id);
                ubjson_ctx_free(&ctx);
            }
        }
    }
    return 0;
}

static std::string cacheArtwork(album_art_data::ptr data)
{
    if (!IsWine() || !data.is_valid())
        return {};

    const auto *bytes = static_cast<const unsigned char *>(data->get_ptr());
    const size_t size = data->get_size();
    if (!bytes || size == 0 || size > MAXDWORD)
        return {};

    const char *ext = ".img";
    if (size >= 8 && bytes[0] == 0x89 && bytes[1] == 'P' &&
        bytes[2] == 'N' && bytes[3] == 'G')
        ext = ".png";
    else if (size >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF)
        ext = ".jpg";
    else if (size >= 6 && memcmp(bytes, "GIF8", 4) == 0)
        ext = ".gif";
    else if (size >= 2 && bytes[0] == 'B' && bytes[1] == 'M')
        ext = ".bmp";
    else if (size >= 12 && memcmp(bytes, "RIFF", 4) == 0 &&
             memcmp(bytes + 8, "WEBP", 4) == 0)
        ext = ".webp";

    // Key the cache by the actual image bytes, not the track ID. Tracks from
    // the same album (or any tracks sharing identical artwork) reuse one file.
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= bytes[i];
        hash *= UINT64_C(1099511628211);
    }

    char hashText[17];
    snprintf(hashText, sizeof(hashText), "%016llX",
             static_cast<unsigned long long>(hash));
    const std::string filename = std::string("foo_mpris_art_") + hashText + ext;
    const std::string windowsDirectory = "Z:\\tmp\\foo_mpris";
    CreateDirectoryA(windowsDirectory.c_str(), nullptr);
    const std::string windowsPath = windowsDirectory + "\\" + filename;

    // Reuse a valid cache entry instead of rewriting the same image every
    // time a new track's Metadata property is queried.
    if (GetFileAttributesA(windowsPath.c_str()) != INVALID_FILE_ATTRIBUTES)
        return "file:///tmp/foo_mpris/" + filename;

    HANDLE file = CreateFileA(
        windowsPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (file == INVALID_HANDLE_VALUE)
    {
        // Another metadata request may have created the same content-hash
        // file between the existence check and CreateFileA.
        if (GetFileAttributesA(windowsPath.c_str()) != INVALID_FILE_ATTRIBUTES)
            return "file:///tmp/foo_mpris/" + filename;
        return {};
    }

    DWORD written = 0;
    const BOOL ok = WriteFile(file, bytes, static_cast<DWORD>(size), &written, nullptr);
    CloseHandle(file);

    if (!ok || written != size)
    {
        DeleteFileA(windowsPath.c_str());
        return {};
    }

    return "file:///tmp/foo_mpris/" + filename;
}
