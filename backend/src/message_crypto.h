// Message-content encryption through OpenSSL's authenticated AES-256-GCM interface.
#pragma once
#include <array>
#include <memory>
#include <cerrno>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#else
#include <windows.h>
#include <sddl.h>
#endif

namespace message_crypto {

using Bytes = std::vector<unsigned char>;

Bytes decode(const std::string& value) {
    if (value.size()%2 || !std::all_of(value.begin(),value.end(),[](unsigned char c) {
        return (c>='0' && c<='9') || (c>='a' && c<='f') || (c>='A' && c<='F');
    })) throw std::runtime_error("Invalid message encryption encoding");
    Bytes result(value.size()/2);
    auto digit=[](unsigned char c) { return c<='9'?c-'0':std::tolower(c)-'a'+10; };
    for(size_t i=0;i<result.size();++i) result[i]=static_cast<unsigned char>((digit(value[i*2])<<4)|digit(value[i*2+1]));
    return result;
}

// Check read-only before generating a default key. Never replace a lost database key.
bool databaseNeedsOriginalKey() {
    if(!fs::exists(DB_PATH)) return false;
    sqlite3* raw=nullptr;
    int opened=sqlite3_open_v2(DB_PATH.string().c_str(),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    if(opened!=SQLITE_OK) throw std::runtime_error("Cannot inspect database before message key setup");
    auto hasRows=[&](const char* sql) {
        sqlite3_stmt* rawStatement=nullptr;
        int prepared=sqlite3_prepare_v2(db.get(),sql,-1,&rawStatement,nullptr);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> statement(rawStatement,sqlite3_finalize);
        if(prepared!=SQLITE_OK) throw std::runtime_error("Cannot inspect message encryption state");
        int result=sqlite3_step(statement.get());
        if(result!=SQLITE_ROW && result!=SQLITE_DONE) throw std::runtime_error("Cannot inspect message encryption state");
        return result==SQLITE_ROW;
    };
    if(hasRows("SELECT 1 FROM sqlite_master WHERE type='table' AND name='message_encryption'") &&
       hasRows("SELECT 1 FROM message_encryption LIMIT 1")) return true;
    if(hasRows("SELECT 1 FROM pragma_table_info('messages') WHERE name='body_ciphertext'") &&
       hasRows("SELECT 1 FROM messages LIMIT 1")) return true;
    return false;
}

fs::path defaultKeyPath() {
#ifdef _WIN32
    const char* home=std::getenv("USERPROFILE");
#else
    const char* home=std::getenv("HOME");
#endif
    if(!home || !*home || !fs::path(home).is_absolute())
        throw std::runtime_error("Cannot locate your home directory; set BB_MESSAGE_KEY_FILE instead");
    return fs::path(home)/".config"/"bountyboard"/"message.key";
}

void createDefaultKey(const fs::path& path) {
    if(databaseNeedsOriginalKey())
        throw std::runtime_error("Message key is missing. Restore the original key to "+path.string()+" or set BB_MESSAGE_KEY_FILE; no replacement key was generated");
    bool createdDirectory=fs::create_directories(path.parent_path());
#ifndef _WIN32
    if(createdDirectory) fs::permissions(path.parent_path(),fs::perms::owner_all,fs::perm_options::replace);
#else
    (void)createdDirectory;
#endif
    std::array<unsigned char,32> random{};
    if(RAND_bytes(random.data(),random.size())!=1) throw std::runtime_error("Secure key generation failed");
    std::string contents=bytesToHex(random.data(),random.size())+"\n";
    OPENSSL_cleanse(random.data(),random.size());
    bool saved=false, alreadyExists=false;
#ifndef _WIN32
    int fd=::open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0) alreadyExists=errno==EEXIST;
    else {
        auto count=::write(fd,contents.data(),contents.size());
        saved=count==static_cast<ssize_t>(contents.size()) && ::fsync(fd)==0;
        ::close(fd);
    }
#else
    // Protected DACL grants the file owner and SYSTEM access without inherited grants.
    PSECURITY_DESCRIPTOR descriptor=nullptr;
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;OW)(A;;FA;;;SY)",SDDL_REVISION_1,&descriptor,nullptr))
        throw std::runtime_error("Cannot protect the generated message key");
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES),descriptor,FALSE};
    HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,&attributes,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    DWORD error=GetLastError();
    LocalFree(descriptor);
    if(file==INVALID_HANDLE_VALUE) alreadyExists=error==ERROR_FILE_EXISTS || error==ERROR_ALREADY_EXISTS;
    else {
        DWORD count=0;
        saved=WriteFile(file,contents.data(),static_cast<DWORD>(contents.size()),&count,nullptr) && count==contents.size() && FlushFileBuffers(file);
        CloseHandle(file);
    }
#endif
    OPENSSL_cleanse(contents.data(),contents.size());
    if(!saved && !alreadyExists) throw std::runtime_error("Cannot save the private message key; check permissions and available disk space");
    if(saved) std::cout << "Created private message key: " << path.string() << ". Back it up separately.\n";
}

class Key {
    std::array<unsigned char,32> bytes_{};
    bool loaded_=false;
public:
    ~Key() { OPENSSL_cleanse(bytes_.data(),bytes_.size()); }
    const unsigned char* data() const {
        if(!loaded_) throw std::runtime_error("Message encryption key is not loaded");
        return bytes_.data();
    }
    void load() {
        const char* setting=std::getenv("BB_MESSAGE_KEY_FILE");
        bool automatic=!setting || !*setting;
        fs::path path=automatic?defaultKeyPath():fs::path(setting);
        if(!path.is_absolute()) throw std::runtime_error("BB_MESSAGE_KEY_FILE must be an absolute path outside the project");
        auto relative=fs::weakly_canonical(path).lexically_relative(fs::weakly_canonical(PROJECT));
        if(!relative.empty() && *relative.begin()!="..")
            throw std::runtime_error("Store the message key outside the project and database directory");
        if(automatic && !fs::exists(path)) createDefaultKey(path);
        std::array<char,68> buffer{};
        size_t size=0;
#ifndef _WIN32
        int fd=::open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
        if(fd<0) throw std::runtime_error("Cannot open message key file");
        struct stat info{};
        if(fstat(fd,&info)!=0 || !S_ISREG(info.st_mode) || info.st_uid!=geteuid() || (info.st_mode&0077)) {
            ::close(fd);
            throw std::runtime_error("Message key must be an owner-only regular file (chmod 600)");
        }
        auto count=::read(fd,buffer.data(),buffer.size());
        ::close(fd);
        if(count<0) throw std::runtime_error("Cannot read message key file");
        size=static_cast<size_t>(count);
#else
        std::ifstream input(path,std::ios::binary);
        if(!input) throw std::runtime_error("Cannot open message key file");
        input.read(buffer.data(),buffer.size()); size=static_cast<size_t>(input.gcount());
#endif
        if(size==buffer.size()) throw std::runtime_error("Message key file is too long");
        std::string text=trim(std::string(buffer.data(),size));
        OPENSSL_cleanse(buffer.data(),buffer.size());
        if(text.size()!=64) throw std::runtime_error("Message key file must contain exactly 64 hexadecimal characters");
        auto decoded=decode(text);
        OPENSSL_cleanse(text.data(),text.size());
        std::copy(decoded.begin(),decoded.end(),bytes_.begin());
        OPENSSL_cleanse(decoded.data(),decoded.size()); loaded_=true;
    }
};
static Key key;

void check(int result) {
    if(result!=1) throw std::runtime_error("Message encryption operation failed");
}
std::string identity(const std::string& context, sqlite3_int64 sender, const std::string& sendId) {
    return "bountyboard/message/v1/"+std::to_string(context.size())+":"+context+":"
        +std::to_string(sender)+":"+std::to_string(sendId.size())+":"+sendId;
}

std::string encrypt(const std::string& plaintext, const std::string& aad) {
    if(plaintext.empty() || plaintext.size()>16000) throw std::runtime_error("Invalid message encryption input");
    std::array<unsigned char,12> nonce{};
    std::array<unsigned char,16> tag{};
    check(RAND_bytes(nonce.data(),nonce.size()));
    std::unique_ptr<EVP_CIPHER_CTX,decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
    if(!ctx) throw std::runtime_error("Cannot allocate encryption context");
    check(EVP_EncryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,key.data(),nonce.data()));
    int length=0,total=0;
    check(EVP_EncryptUpdate(ctx.get(),nullptr,&length,reinterpret_cast<const unsigned char*>(aad.data()),aad.size()));
    Bytes ciphertext(plaintext.size()+16);
    check(EVP_EncryptUpdate(ctx.get(),ciphertext.data(),&length,reinterpret_cast<const unsigned char*>(plaintext.data()),plaintext.size()));
    total=length;
    check(EVP_EncryptFinal_ex(ctx.get(),ciphertext.data()+total,&length)); total+=length;
    check(EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_GET_TAG,tag.size(),tag.data()));
    return "v1:"+bytesToHex(nonce.data(),nonce.size())+":"+bytesToHex(tag.data(),tag.size())+":"+bytesToHex(ciphertext.data(),total);
}

std::string decrypt(const std::string& envelope, const std::string& aad) {
    if(envelope.size()<63 || envelope.size()>32061 || envelope.compare(0,3,"v1:") || envelope[27]!=':' || envelope[60]!=':')
        throw std::runtime_error("Invalid encrypted message format");
    auto nonce=decode(envelope.substr(3,24)), tag=decode(envelope.substr(28,32)), ciphertext=decode(envelope.substr(61));
    std::unique_ptr<EVP_CIPHER_CTX,decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);
    if(!ctx) throw std::runtime_error("Cannot allocate encryption context");
    check(EVP_DecryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,key.data(),nonce.data()));
    int length=0,total=0;
    check(EVP_DecryptUpdate(ctx.get(),nullptr,&length,reinterpret_cast<const unsigned char*>(aad.data()),aad.size()));
    Bytes plaintext(ciphertext.size()+16);
    check(EVP_DecryptUpdate(ctx.get(),plaintext.data(),&length,ciphertext.data(),ciphertext.size())); total=length;
    check(EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_SET_TAG,tag.size(),tag.data()));
    if(EVP_DecryptFinal_ex(ctx.get(),plaintext.data()+total,&length)!=1) {
        OPENSSL_cleanse(plaintext.data(),plaintext.size());
        throw std::runtime_error("Message authentication failed; check the encryption key and database integrity");
    }
    total+=length;
    std::string result(reinterpret_cast<const char*>(plaintext.data()),total);
    OPENSSL_cleanse(plaintext.data(),plaintext.size());
    return result;
}
} // namespace message_crypto
