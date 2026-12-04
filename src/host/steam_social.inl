// Steam client presence and direct-message events on the existing CM transport.
// Message field definitions match the Steam client login, friends, and
// FriendMessages protobufs. Chat bodies are never logged or stored.
std::shared_ptr<cm_session> connect_steam_cm(
    uint64_t id, const std::string& account, const std::string& token,
    const std::function<bool()>& cancelled,
    const std::function<void(const cm_packet_view&)>& on_packet, std::string& error,
    uint64_t* logon_result = nullptr) {
  std::string json;
  if (!http_get_text(
          "https://api.steampowered.com/ISteamDirectory/GetCMListForConnect/v1/?cmtype=websockets&cellid=0",
          &json, &error))
    return {};
  std::vector<std::string> hosts;
  try {
    const auto root=winrt::Windows::Data::Json::JsonObject::Parse(winrt::hstring(u8to16(json)));
    const auto entries=root.GetNamedObject(L"response").GetNamedArray(L"serverlist");
    for (uint32_t i=0; i<entries.Size() && hosts.size()<6; ++i) {
      auto server=entries.GetObjectAt(i);
      if (server.HasKey(L"endpoint"))
        hosts.push_back(u16to8(std::wstring(server.GetNamedString(L"endpoint").c_str())));
    }
  } catch (...) {}
  error="No Steam CM WebSocket servers available";
  for (const auto& host : hosts) {
    if (cancelled()) return {};
    auto cm=std::make_shared<cm_session>();
    cm->on_packet=on_packet;
    if (!cm->connect(host,&error)) continue;
    pb_writer hello;
    hello.write_uint32(1,65580);
    cm->send_proto(9805,{},hello);
    pb_writer logon;
    logon.write_uint32(1,65580);
    logon.write_uint32(5,1771);
    logon.write_string(6,"english");
    logon.write_uint32(7,16);
    logon.write_uint32(8,1);  // Persisted QR session, per the Steam logon schema.
    if (on_packet) logon.write_uint32(33,2);  // Modern Steam friends chat.
    logon.write_string(50,account);
    logon.write_string(96,"tiramisu-xbox");
    logon.write_uint32(102,1);
    logon.write_string(108,token);
    cm->steamid=id;
    if (!cm->send_proto(5514,{},logon)) {
      error="Steam CM logon send failed";
      continue;
    }
    std::vector<uint8_t> body;
    if (!cm->recv_emsg(751,&body)) {
      error="Steam CM logon timed out";
      continue;
    }
    uint64_t result=0, heartbeat=0;
    pb_reader reader{body.data(),body.size()};
    uint32_t field, wire;
    while (reader.next(&field,&wire)) {
      if (field==1 && wire==0) reader.read_varint(&result);
      else if (field==3 && wire==0) reader.read_varint(&heartbeat);
      else if (!reader.skip(wire)) break;
    }
    if (logon_result) *logon_result=result;
    if (result==1) {
      cm->heartbeat_seconds=int(std::clamp<uint64_t>(heartbeat ? heartbeat : 20,5,120));
      return cm;
    }
    error="Steam CM rejected the session (code " + std::to_string(result) + ")";
    if (result!=3 && result!=6 && result!=10 && result!=20) break;
  }
  return {};
}

steam_social_snapshot g_social;
uint64_t g_social_generation = 0, g_social_serial = 0, g_social_retry_after = 0;
bool g_social_running = false;

struct steam_social_connection {
  uint64_t generation;
  bool roster_loaded = false;
  std::unordered_map<uint64_t,steam_social_friend> friends;
  std::vector<uint64_t> request_personas;
  std::deque<std::array<uint64_t,3>> recent_messages;

  void notify(uint64_t friend_id, std::string text) {
    if (g_social.notifications.size() >= 40) g_social.notifications.pop_back();
    g_social.notifications.insert(g_social.notifications.begin(),
                                  {++g_social_serial, friend_id, std::move(text)});
  }

  void handle(const cm_packet_view& packet) {
    if (packet.emsg!=766 && packet.emsg!=767 &&
        !(packet.emsg==152 && packet.target_job_name=="FriendMessagesClient.IncomingMessage#1"))
      return;
    std::lock_guard<std::mutex> lock(g_mu);
    if (generation!=g_account_generation) return;
    if (packet.emsg==152) {
      uint64_t id=0,type=0,echo=0,ordinal=0;
      uint32_t timestamp=0;
      pb_reader r{packet.body,packet.body_len};
      uint32_t field,wire;
      while (r.next(&field,&wire)) {
        bool valid=true;
        if (field==1 && wire==1) valid=r.read_fixed64(&id);
        else if (field==2 && wire==0) valid=r.read_varint(&type);
        else if (field==5 && wire==5) valid=r.read_fixed32(&timestamp);
        else if (field==6 && wire==0) valid=r.read_varint(&ordinal);
        else if (field==7 && wire==0) valid=r.read_varint(&echo);
        else valid=r.skip(wire);
        if (!valid) return;
      }
      if (!id || type!=1 || echo) return;
      if (timestamp || ordinal) {
        const std::array<uint64_t,3> key{id,timestamp,ordinal};
        if (std::find(recent_messages.begin(),recent_messages.end(),key)!=recent_messages.end()) return;
        if (recent_messages.size()>=128) recent_messages.pop_front();
        recent_messages.push_back(key);
      }
      notify(id,"New Steam message");
      return;
    }
    bool incremental=false;
    std::vector<pb_reader> entries;
    pb_reader outer{packet.body,packet.body_len};
    uint32_t field,wire;
    while (outer.next(&field,&wire)) {
      uint64_t value;
      const uint8_t* bytes;
      size_t size;
      if (field==1 && wire==0 && packet.emsg==767) {
        if (!outer.read_varint(&value)) return;
        incremental=value!=0;
      } else if (field==2 && wire==2) {
        if (!outer.read_bytes(&bytes,&size)) return;
        if (entries.size()<3000) entries.push_back({bytes,size});
      } else if (!outer.skip(wire)) return;
    }
    if (packet.emsg==767 && !incremental) friends.clear();
    for (auto r : entries) {
      uint64_t id=0,state=0,appid=0;
      bool has_state=false,has_game=false,valid=true;
      std::string name,game;
      while (r.next(&field,&wire)) {
        const uint8_t* bytes;
        size_t size;
        if (field==1 && wire==1) valid=r.read_fixed64(&id);
        else if (field==2 && wire==0) { has_state=true; valid=r.read_varint(&state); }
        else if (field==3 && wire==0 && packet.emsg==766) {
          has_game=true; valid=r.read_varint(&appid);
        } else if ((field==15 || field==55) && wire==2 && packet.emsg==766) {
          valid=r.read_bytes(&bytes,&size);
          if (valid && size<=512) {
            if (field==15) name.assign(reinterpret_cast<const char*>(bytes),size);
            else { has_game=true; game.assign(reinterpret_cast<const char*>(bytes),size); }
          }
        } else valid=r.skip(wire);
        if (!valid) break;
      }
      if (!valid || !id) continue;
      if (packet.emsg==767) {
        if (state==3) {
          if (friends.try_emplace(id,steam_social_friend{id}).second)
            request_personas.push_back(id);
        } else {
          if (incremental && roster_loaded && state==2) notify(id,"Steam friend request");
          friends.erase(id);
        }
        continue;
      }
      const auto at=friends.find(id);
      if (at==friends.end()) continue;
      auto& friend_info=at->second;
      if (!name.empty()) friend_info.name=std::move(name);
      if (has_state) friend_info.state=int(std::min<uint64_t>(state,7));
      if (has_game) friend_info.game=game.empty() && appid!=0 ?
          "Steam App " + std::to_string(appid) : std::move(game);
      if (has_state && state==0 && !has_game) friend_info.game.clear();
    }
    if (packet.emsg==767 && !incremental) roster_loaded=true;
    if (!roster_loaded) return;
    g_social.friends_loaded=true;
    g_social.friends.clear();
    for (const auto& entry : friends) g_social.friends.push_back(entry.second);
    std::sort(g_social.friends.begin(),g_social.friends.end(),[](const auto& a,const auto& b) {
      const auto rank=[](const auto& f) { return !f.game.empty() ? 2 : f.state!=0 ? 1 : 0; };
      if (rank(a)!=rank(b)) return rank(a)>rank(b);
      if (a.name!=b.name) return a.name<b.name;
      return a.id<b.id;
    });
  }
};

void finish_steam_social(uint64_t generation, const std::string& status,
                         bool needs_relink = false) {
  std::lock_guard<std::mutex> lock(g_mu);
  g_social_running=false;
  g_social_retry_after=0;
  if (generation==g_account_generation) {
    g_social.status=status;
    g_social.needs_relink=needs_relink;
    g_social_retry_after=GetTickCount64()+30000;
  }
}

void run_steam_social(uint64_t generation, uint64_t id, std::string account, std::string token) {
  std::string error="Steam friends disconnected. Reconnecting…";
  uint64_t logon_result=0;
  auto cancelled=[generation] {
    std::lock_guard<std::mutex> lock(g_mu);
    return generation!=g_account_generation || !g_acct.signed_in;
  };
  try {
    ensure_winrt_mta();
    steam_social_connection social{generation};
    const auto cm=connect_steam_cm(id,account,token,cancelled,
                                   [&](const cm_packet_view& packet){social.handle(packet);},error,&logon_result);
    if (cm && !cancelled()) {
      {
        std::lock_guard<std::mutex> lock(g_mu);
        if (generation==g_account_generation) g_social.status="Connected to Steam";
      }
      auto heartbeat=GetTickCount64()+uint64_t(cm->heartbeat_seconds)*1000;
      error="Steam friends disconnected. Reconnecting…";
      while (!cancelled() && !cm->disconnected()) {
        if (!social.request_personas.empty()) {
          for (size_t start=0; start<social.request_personas.size(); start+=100) {
            pb_writer req;
            req.write_uint32(1,1|2|16|256);
            for (size_t i=start; i<std::min(start+100,social.request_personas.size()); ++i)
              req.write_fixed64(2,social.request_personas[i]);
            if (!cm->send_proto(815,{},req)) break;
          }
          social.request_personas.clear();
        }
        const auto now=GetTickCount64();
        if (now>=heartbeat) {
          if (!cm->send_proto(703,{},{})) break;
          heartbeat=now+uint64_t(cm->heartbeat_seconds)*1000;
        }
        cm->recv_emsg(0,nullptr,500);
      }
    }
  } catch (...) {
    error="Steam friends connection failed. Retrying…";
  }
  const bool denied = logon_result==5 || logon_result==15 || logon_result==42 || logon_result==65;
  finish_steam_social(generation, denied ? "Steam rejected the saved session. Re-link with Steam Mobile."
                                         : error, denied);
}
