// Context-based messaging. Included after the existing HTTP, session and SQLite helpers.
namespace messaging {

constexpr const char* NOW = "strftime('%Y-%m-%dT%H:%M:%fZ','now')";

class Statement {
    sqlite3_stmt* value_ = nullptr;
public:
    Statement(sqlite3* db, const std::string& sql) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &value_, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db));
    }
    ~Statement() { sqlite3_finalize(value_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    void bind(int position, const std::string& value) {
        if (sqlite3_bind_text(value_, position, value.c_str(), static_cast<int>(value.size()), SQLITE_TRANSIENT) != SQLITE_OK)
            throw std::runtime_error("Could not bind text");
    }
    void bind(int position, sqlite3_int64 value) {
        if (sqlite3_bind_int64(value_, position, value) != SQLITE_OK)
            throw std::runtime_error("Could not bind integer");
    }
    bool row() {
        int result = sqlite3_step(value_);
        if (result == SQLITE_ROW) return true;
        if (result == SQLITE_DONE) return false;
        throw std::runtime_error(sqlite3_errmsg(sqlite3_db_handle(value_)));
    }
    void execute() {
        if (row()) throw std::runtime_error("Unexpected database row");
    }
    std::string text(int position) const { return columnText(value_, position); }
    sqlite3_int64 number(int position) const { return sqlite3_column_int64(value_, position); }
};

class Transaction {
    sqlite3* db_;
    bool committed_ = false;
public:
    explicit Transaction(sqlite3* db) : db_(db) { execSql(db_, "BEGIN IMMEDIATE;"); }
    ~Transaction() {
        if (!committed_) sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
    void commit() { execSql(db_, "COMMIT;"); committed_ = true; }
};

// Runs before accepting traffic. Legacy message text is never copied to a backup file.
void initializeEncryption(sqlite3* db) {
    execSql(db,"PRAGMA secure_delete=ON;");
    const std::string checkText="BountyBoard message key check v1";
    const std::string checkAad="bountyboard/key-check/v1";
    {
        Transaction transaction(db);
        bool legacy=false, verified=false;
        {
            Statement columns(db,"PRAGMA table_info(messages)");
            while(columns.row()) if(columns.text(1)=="body") legacy=true;
            Statement marker(db,"SELECT key_check FROM message_encryption WHERE singleton=1");
            if(marker.row()) {
                if(message_crypto::decrypt(marker.text(0),checkAad)!=checkText)
                    throw std::runtime_error("Incorrect message encryption key");
                verified=true;
            }
        }
        if(legacy) {
            if(verified) throw std::runtime_error("Unexpected plaintext message table in an encrypted database");
            execSql(db,readTextFile(PROJECT/"database/migrations/001_encrypt_messages.sql"));
            sqlite3_int64 sequence=0;
            {
                Statement previousSequence(db,"SELECT seq FROM sqlite_sequence WHERE name='messages'");
                if(previousSequence.row()) sequence=previousSequence.number(0);
                Statement rows(db,"SELECT message_id,context_id,sender_id,client_message_id,body,created_at FROM messages ORDER BY message_id");
                while(rows.row()) {
                    std::string plaintext=rows.text(4);
                    auto encrypted=message_crypto::encrypt(plaintext,message_crypto::identity(rows.text(1),rows.number(2),rows.text(3)));
                    OPENSSL_cleanse(plaintext.data(),plaintext.size());
                    Statement insert(db,"INSERT INTO messages_encrypted_migration(message_id,context_id,sender_id,client_message_id,body_ciphertext,created_at) VALUES(?,?,?,?,?,?)");
                    insert.bind(1,rows.number(0)); insert.bind(2,rows.text(1)); insert.bind(3,rows.number(2));
                    insert.bind(4,rows.text(3)); insert.bind(5,encrypted); insert.bind(6,rows.text(5)); insert.execute();
                }
            }
            // DROP removes the old message triggers/indexes; the schema restores them below.
            execSql(db,"DROP TABLE messages; ALTER TABLE messages_encrypted_migration RENAME TO messages;");
            execSql(db,readTextFile(SCHEMA_PATH));
            {
                Statement savedSequence(db,"UPDATE sqlite_sequence SET seq=MAX(seq,?) WHERE name='messages'");
                savedSequence.bind(1,sequence); savedSequence.execute();
                Statement missingSequence(db,"INSERT INTO sqlite_sequence(name,seq) SELECT 'messages',? WHERE NOT EXISTS(SELECT 1 FROM sqlite_sequence WHERE name='messages')");
                missingSequence.bind(1,sequence); missingSequence.execute();
            }
        } else if(!verified) {
            Statement count(db,"SELECT COUNT(*) FROM messages"); count.row();
            if(count.number(0)) throw std::runtime_error("Encrypted messages are missing their key verification record");
        }
        if(!verified) {
            Statement marker(db,"INSERT INTO message_encryption(singleton,key_check,cleanup_pending) VALUES(1,?,?)");
            marker.bind(1,message_crypto::encrypt(checkText,checkAad)); marker.bind(2,legacy?1:0); marker.execute();
        }
        transaction.commit();
    }
    bool cleanup=false;
    {
        Statement marker(db,"SELECT cleanup_pending FROM message_encryption WHERE singleton=1");
        if(marker.row()) cleanup=marker.number(0)!=0;
    }
    if(cleanup) {
        auto checkpoint=[&]() {
            Statement result(db,"PRAGMA wal_checkpoint(TRUNCATE)");
            if(!result.row() || result.number(0)!=0) throw std::runtime_error("Encryption migration needs exclusive database access; stop other servers and restart");
        };
        checkpoint();
        execSql(db,"VACUUM;");
        checkpoint();
        execSql(db,"UPDATE message_encryption SET cleanup_pending=0 WHERE singleton=1;");
        checkpoint();
    }
}

void event(sqlite3* db, const std::string& contextId, int actor, const std::string& kind) {
    Statement insert(db, "INSERT INTO context_events(context_id,actor_id,event_type) VALUES(?,NULLIF(?,0),?)");
    insert.bind(1, contextId); insert.bind(2, actor); insert.bind(3, kind); insert.execute();
}

std::string ensureContext(sqlite3* db, int taskId) {
    Statement task(db,
        "SELECT t.host_id,t.assigned_client_id,t.title,t.description,t.budget_cents,t.payment_method,"
        "t.deadline,t.work_mode,t.location_label,t.status,"
        "COALESCE((SELECT id FROM applications WHERE task_id=t.id AND client_id=t.assigned_client_id "
        "AND status='accepted' ORDER BY id DESC LIMIT 1),0) "
        "FROM tasks t WHERE t.id=? AND t.assigned_client_id IS NOT NULL "
        "AND t.status IN ('assigned','completed')");
    task.bind(1, taskId);
    if (!task.row()) return "";
    std::string key = task.number(10) ? "application:" + std::to_string(task.number(10))
        : "legacy:" + std::to_string(taskId) + ":" + std::to_string(task.number(1));
    Statement existing(db, "SELECT context_id FROM message_contexts WHERE assignment_key=?");
    existing.bind(1, key);
    if (existing.row()) return existing.text(0);

    std::string id = "ctx_" + randomToken(16);
    Statement insert(db,
        "INSERT INTO message_contexts(context_id,assignment_key,task_id,host_id,client_id,task_title,"
        "task_description,budget_cents,payment_method,deadline,work_mode,location_label,closed_at) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,CASE WHEN ?='completed' THEN strftime('%Y-%m-%dT%H:%M:%fZ','now') ELSE NULL END)");
    insert.bind(1, id); insert.bind(2, key); insert.bind(3, taskId);
    insert.bind(4, task.number(0)); insert.bind(5, task.number(1));
    insert.bind(6, task.text(2)); insert.bind(7, task.text(3)); insert.bind(8, task.number(4));
    insert.bind(9, task.text(5)); insert.bind(10, task.text(6));
    insert.bind(11, task.text(7)); insert.bind(12, task.text(8)); insert.bind(13, task.text(9));
    insert.execute();
    event(db, id, 0, "created");
    if (task.text(9) == "completed") event(db, id, 0, "closed");
    return id;
}

void backfill(sqlite3* db) {
    Transaction transaction(db);
    std::vector<int> ids;
    {
        Statement tasks(db, "SELECT id FROM tasks WHERE assigned_client_id IS NOT NULL AND status IN ('assigned','completed')");
        while (tasks.row()) ids.push_back(static_cast<int>(tasks.number(0)));
    }
    for (int id : ids) ensureContext(db, id);
    transaction.commit();
}

void closeForTask(sqlite3* db, int taskId, int actor) {
    std::vector<std::string> ids;
    {
        Statement contexts(db, "SELECT context_id FROM message_contexts WHERE task_id=? AND closed_at IS NULL");
        contexts.bind(1, taskId);
        while (contexts.row()) ids.push_back(contexts.text(0));
    }
    for (const auto& id : ids) {
        Statement close(db, "UPDATE message_contexts SET closed_at=" + std::string(NOW) + ",updated_at=" + NOW + " WHERE context_id=?");
        close.bind(1, id); close.execute(); event(db, id, actor, "closed");
    }
}

struct Context {
    std::string id, title, state, otherName, otherUsername;
    int taskId = 0, requester = 0;
    bool readOnly = true;
    sqlite3_int64 unread = 0, retryAfter = 0;
};

std::optional<Context> context(sqlite3* db, const std::string& id, int user) {
    Statement query(db,
        "SELECT c.context_id,c.task_id,c.task_title,c.request_state,COALESCE(c.requested_by_id,0),"
        "u.display_name,u.username,"
        "(c.closed_at IS NOT NULL OR t.status!='assigned' OR t.host_id!=c.host_id OR t.assigned_client_id IS NOT c.client_id),"
        "(SELECT COUNT(*) FROM messages m WHERE m.context_id=c.context_id AND m.sender_id!=? "
        "AND m.message_id>COALESCE((SELECT last_read_message_id FROM message_reads WHERE context_id=c.context_id AND user_id=?),0)),"
        "CASE WHEN c.request_state='declined' THEN MAX(0,60-(strftime('%s','now')-strftime('%s',c.decided_at))) ELSE 0 END "
        "FROM message_contexts c JOIN tasks t ON t.id=c.task_id "
        "JOIN users u ON u.id=CASE WHEN c.host_id=? THEN c.client_id ELSE c.host_id END "
        "WHERE c.context_id=? AND ? IN (c.host_id,c.client_id)");
    query.bind(1, user); query.bind(2, user); query.bind(3, user); query.bind(4, id); query.bind(5, user);
    if (!query.row()) return std::nullopt;
    Context result;
    result.id=query.text(0); result.taskId=static_cast<int>(query.number(1)); result.title=query.text(2);
    result.state=query.text(3); result.requester=static_cast<int>(query.number(4));
    result.otherName=query.text(5); result.otherUsername=query.text(6); result.readOnly=query.number(7)!=0;
    result.unread=query.number(8); result.retryAfter=query.number(9);
    return result;
}

std::string contextJson(const Context& value, int user) {
    return "{\"contextId\":" + jstr(value.id) + ",\"taskId\":" + std::to_string(value.taskId)
        + ",\"taskTitle\":" + jstr(value.title) + ",\"requestState\":" + jstr(value.state)
        + ",\"incomingRequest\":" + (value.state=="pending" && value.requester!=user ? "true" : "false")
        + ",\"otherDisplayName\":" + jstr(value.otherName) + ",\"otherUsername\":" + jstr(value.otherUsername)
        + ",\"readOnly\":" + (value.readOnly ? "true" : "false")
        + ",\"unreadCount\":" + std::to_string(value.unread)
        + ",\"retryAfter\":" + std::to_string(value.retryAfter) + "}";
}

std::optional<sqlite3_int64> positiveNumber(const std::string& text, bool allowZero=false) {
    if (text.empty() || text.size()>19 || !std::all_of(text.begin(),text.end(),[](unsigned char c){return std::isdigit(c);}))
        return std::nullopt;
    try {
        auto value=std::stoll(text);
        if (value<0 || (!allowZero && value==0)) return std::nullopt;
        return value;
    } catch (...) { return std::nullopt; }
}

std::string messageJson(Statement& query, int user, const std::string& contextId) {
    return "{\"messageId\":" + std::to_string(query.number(0))
        + ",\"senderIsMe\":" + (query.number(1)==user ? "true" : "false")
        + ",\"body\":" + jstr(message_crypto::decrypt(query.text(2),message_crypto::identity(contextId,query.number(1),query.text(4)))) + ",\"createdAt\":" + jstr(query.text(3))
        + ",\"clientMessageId\":" + jstr(query.text(4)) + "}";
}

bool validBody(const std::string& body) {
    if (body.empty() || body.size()>16000 || trim(body).empty()) return false;
    size_t characters=0;
    // Validate UTF-8, counting Unicode scalar values rather than bytes.
    for (size_t i=0;i<body.size();) {
        auto first=static_cast<unsigned char>(body[i]);
        unsigned value=0; size_t length=0;
        if (first<0x80) { value=first; length=1; }
        else if (first>=0xc2 && first<=0xdf) { value=first&0x1f; length=2; }
        else if (first>=0xe0 && first<=0xef) { value=first&0x0f; length=3; }
        else if (first>=0xf0 && first<=0xf4) { value=first&7; length=4; }
        else return false;
        if (i+length>body.size()) return false;
        for (size_t next=1;next<length;++next) {
            auto byte=static_cast<unsigned char>(body[i+next]);
            if ((byte&0xc0)!=0x80) return false;
            value=(value<<6)|(byte&0x3f);
        }
        if ((length==3 && value<0x800) || (length==4 && value<0x10000)
            || value>0x10ffff || (value>=0xd800 && value<=0xdfff)
            || (value<32 && value!=9 && value!=10 && value!=13) || value==127) return false;
        i+=length;
        if (++characters>4000) return false;
    }
    return true;
}

Response listContexts(sqlite3* db, const Request& req, int user) {
    sqlite3_int64 offset=0;
    auto input=req.query.find("offset");
    if (input!=req.query.end()) {
        auto parsed=positiveNumber(input->second,true);
        if (!parsed || *parsed>100000) return jsonError(400,"Invalid conversation offset.");
        offset=*parsed;
    }
    std::vector<std::string> ids;
    {
        Statement query(db, "SELECT context_id FROM message_contexts WHERE ? IN (host_id,client_id) "
            "ORDER BY updated_at DESC,context_id DESC LIMIT 51 OFFSET ?");
        query.bind(1,user); query.bind(2,offset);
        while(query.row()) ids.push_back(query.text(0));
    }
    bool more=ids.size()>50;
    if(more) ids.pop_back();
    std::string output="{\"contexts\":[";
    for(size_t i=0;i<ids.size();++i) {
        if(i) output+=",";
        output+=contextJson(*context(db,ids[i],user),user);
    }
    Statement totals(db,
        "SELECT (SELECT COUNT(*) FROM messages m JOIN message_contexts c ON c.context_id=m.context_id "
        "WHERE ? IN(c.host_id,c.client_id) AND m.sender_id!=? AND m.message_id>"
        "COALESCE((SELECT last_read_message_id FROM message_reads WHERE context_id=c.context_id AND user_id=?),0)),"
        "(SELECT COUNT(*) FROM message_contexts WHERE ? IN(host_id,client_id) AND request_state='pending' "
        "AND requested_by_id!=? AND closed_at IS NULL)");
    for(int i=1;i<=5;++i) totals.bind(i,user);
    totals.row();
    output+="],\"unreadCount\":"+std::to_string(totals.number(0))
        +",\"requestCount\":"+std::to_string(totals.number(1))
        +",\"nextOffset\":"+(more?std::to_string(offset+50):"null")+"}";
    return jsonResponse(200,output);
}

Response history(sqlite3* db, const Request& req, const Context& value, int user) {
    bool after=req.query.count("after")!=0, before=req.query.count("before")!=0;
    if(after && before) return jsonError(400,"Choose a single message cursor.");
    sqlite3_int64 cursor=0;
    if(after || before) {
        auto parsed=positiveNumber(req.query.at(after?"after":"before"),after);
        if(!parsed) return jsonError(400,"Invalid message cursor.");
        cursor=*parsed;
    }
    std::string sql="SELECT message_id,sender_id,body_ciphertext,created_at,client_message_id FROM messages WHERE context_id=?";
    if(after) sql+=" AND message_id>?";
    if(before) sql+=" AND message_id<?";
    sql+=after?" ORDER BY message_id ASC LIMIT 51":" ORDER BY message_id DESC LIMIT 51";
    Statement query(db,sql);
    query.bind(1,value.id);
    if(after || before) query.bind(2,cursor);
    std::vector<std::string> rows;
    while(query.row()) rows.push_back(messageJson(query,user,value.id));
    bool more=rows.size()>50;
    if(more) rows.pop_back();
    if(!after) std::reverse(rows.begin(),rows.end());
    std::string output="{\"context\":"+contextJson(value,user)+",\"messages\":[";
    for(size_t i=0;i<rows.size();++i){if(i)output+=",";output+=rows[i];}
    output+="],\"hasOlder\":"+std::string(!after && more?"true":"false")
        +",\"hasMore\":"+(after && more?"true":"false")+"}";
    return jsonResponse(200,output);
}

Response requestChat(sqlite3* db, const Context& value, int user) {
    if(value.readOnly) return jsonError(409,"This task's correspondence is read-only.");
    if(value.state=="pending" || value.state=="accepted")
        return jsonResponse(200,"{\"context\":"+contextJson(value,user)+"}");
    if(value.retryAfter>0) {
        Response response=jsonError(429,"The request was declined. Wait a minute before requesting again.");
        response.headers.push_back({"Retry-After",std::to_string(value.retryAfter)});
        return response;
    }
    Statement update(db,"UPDATE message_contexts SET request_state='pending',requested_by_id=?,requested_at="
        +std::string(NOW)+",decided_at=NULL,updated_at="+NOW+" WHERE context_id=?");
    update.bind(1,user);update.bind(2,value.id);update.execute();
    event(db,value.id,user,"requested");
    return jsonResponse(200,"{\"context\":"+contextJson(*context(db,value.id,user),user)+"}");
}

Response decideRequest(sqlite3* db, const Request& req, const Context& value, int user) {
    if(value.readOnly) return jsonError(409,"This task's correspondence is read-only.");
    if(value.requester==user || value.requester==0) return jsonError(403,"Only the recipient can decide this request.");
    auto form=parseKeyValues(req.body);
    std::string decision=form["decision"];
    if(decision!="accepted" && decision!="declined") return jsonError(400,"Choose accepted or declined.");
    if(value.state!="pending") {
        if(value.state==decision) return jsonResponse(200,"{\"context\":"+contextJson(value,user)+"}");
        return jsonError(409,"This request has already been decided.");
    }
    Statement update(db,"UPDATE message_contexts SET request_state=?,decided_at="+std::string(NOW)
        +",updated_at="+NOW+" WHERE context_id=?");
    update.bind(1,decision);update.bind(2,value.id);update.execute();
    event(db,value.id,user,decision);
    return jsonResponse(200,"{\"context\":"+contextJson(*context(db,value.id,user),user)+"}");
}

Response send(sqlite3* db, const Request& req, const Context& value, int user) {
    auto form=parseKeyValues(req.body);
    std::string body=form["body"], key=form["client_message_id"];
    if(!std::regex_match(key,std::regex("[A-Za-z0-9_-]{16,80}")) || !validBody(body))
        return jsonError(400,"Use a valid send identifier and 1-4,000 characters of plain text.");
    {
        Statement previous(db,"SELECT message_id,sender_id,body_ciphertext,created_at,client_message_id FROM messages "
            "WHERE context_id=? AND sender_id=? AND client_message_id=?");
        previous.bind(1,value.id);previous.bind(2,user);previous.bind(3,key);
        if(previous.row()) {
            if(message_crypto::decrypt(previous.text(2),message_crypto::identity(value.id,user,key))!=body) return jsonError(409,"This send identifier was already used for different text.");
            return jsonResponse(200,"{\"message\":"+messageJson(previous,user,value.id)+"}");
        }
    }
    if(value.readOnly) return jsonError(409,"This task's correspondence is read-only.");
    if(value.state!="accepted") return jsonError(403,"The recipient must accept messaging first.");
    Statement count(db,"SELECT COUNT(*) FROM messages WHERE sender_id=? "
        "AND created_at>=strftime('%Y-%m-%dT%H:%M:%fZ','now','-60 seconds')");
    count.bind(1,user);count.row();
    if(count.number(0)>=20) {
        Response response=jsonError(429,"Please wait before sending more messages.");
        response.headers.push_back({"Retry-After","60"});
        return response;
    }
    Statement insert(db,"INSERT INTO messages(context_id,sender_id,client_message_id,body_ciphertext) VALUES(?,?,?,?)");
    insert.bind(1,value.id);insert.bind(2,user);insert.bind(3,key);insert.bind(4,message_crypto::encrypt(body,message_crypto::identity(value.id,user,key)));insert.execute();
    sqlite3_int64 id=sqlite3_last_insert_rowid(db);
    Statement update(db,"UPDATE message_contexts SET updated_at="+std::string(NOW)+" WHERE context_id=?");
    update.bind(1,value.id);update.execute();
    Statement saved(db,"SELECT message_id,sender_id,body_ciphertext,created_at,client_message_id FROM messages WHERE message_id=?");
    saved.bind(1,id);saved.row();
    return jsonResponse(201,"{\"message\":"+messageJson(saved,user,value.id)+"}");
}

Response markRead(sqlite3* db, const Request& req, const Context& value, int user) {
    auto form=parseKeyValues(req.body);
    auto id=positiveNumber(form["message_id"]);
    if(!id) return jsonError(400,"Invalid read position.");
    Statement exists(db,"SELECT 1 FROM messages WHERE context_id=? AND message_id=?");
    exists.bind(1,value.id);exists.bind(2,*id);
    if(!exists.row()) return jsonError(400,"Read position must belong to this context.");
    Statement update(db,"INSERT INTO message_reads(context_id,user_id,last_read_message_id) VALUES(?,?,?) "
        "ON CONFLICT(context_id,user_id) DO UPDATE SET last_read_message_id=MAX(last_read_message_id,excluded.last_read_message_id)");
    update.bind(1,value.id);update.bind(2,user);update.bind(3,*id);update.execute();
    return jsonResponse(200,"{\"ok\":true}");
}

Response route(sqlite3* db, const Request& req, int user) {
    std::string role;
    if(!user || !userRole(db,user,role)) return jsonError(401,"Sign in first.");
    // Browser writes must carry an explicit matching Origin, including proxied HTTPS.
    if(req.method!="GET") {
        auto origin=req.headers.find("origin");
        if(origin==req.headers.end() || origin->second=="null" || trim(origin->second).empty() || !originAllowed(req))
            return jsonError(403,"A same-origin messaging request is required.");
        std::string expected=(isHttpsRequest(req)?"https://":"http://");
        auto host=req.headers.find("x-forwarded-host");
        if(host==req.headers.end()) host=req.headers.find("host");
        if(host==req.headers.end() || lower(trim(origin->second))!=expected+lower(trim(host->second)))
            return jsonError(403,"A same-origin messaging request is required.");
    }
    if(req.path=="/api/message-contexts" && req.method=="GET") return listContexts(db,req,user);
    std::smatch match;
    if(!std::regex_match(req.path,match,std::regex("^/api/message-contexts/(ctx_[a-f0-9]{32})(?:/(messages|request|decision|read))?$")))
        return jsonError(404,"Message context not found.");
    std::string id=match[1].str(), action=match[2].str();
    if(req.method=="GET") {
        auto value=context(db,id,user);
        if(!value) return jsonError(404,"Message context not found.");
        if(action.empty()) return jsonResponse(200,"{\"context\":"+contextJson(*value,user)+"}");
        if(action=="messages") return history(db,req,*value,user);
        return jsonError(405,"Method not allowed.");
    }
    if(req.method!="POST") return jsonError(405,"Method not allowed.");
    Transaction transaction(db);
    auto value=context(db,id,user);
    if(!value) return jsonError(404,"Message context not found.");
    Response response;
    if(action=="request") response=requestChat(db,*value,user);
    else if(action=="decision") response=decideRequest(db,req,*value,user);
    else if(action=="messages") response=send(db,req,*value,user);
    else if(action=="read") response=markRead(db,req,*value,user);
    else return jsonError(405,"Method not allowed.");
    if(response.status<400) transaction.commit();
    return response;
}

} // namespace messaging

void initializeMessaging(sqlite3* db) { messaging::initializeEncryption(db); messaging::backfill(db); }
