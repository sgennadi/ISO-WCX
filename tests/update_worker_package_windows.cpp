#include "iso_wcx/update_worker_package.hpp"
#include "iso_wcx/signed_update.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <algorithm>
#include <iterator>
using namespace iso_wcx::update;
namespace {
using Bytes=std::vector<std::uint8_t>;
void need(bool yes,const char* why){if(!yes)throw std::runtime_error(why);}
Bytes read(const std::filesystem::path& p) {
    std::ifstream in(p,std::ios::binary);need(bool(in),"cannot read fixture ZIP");
    return {std::istreambuf_iterator<char>(in),{}};
}
Bytes manifest(std::string_view tag,std::string_view digest) {
    auto s=std::string(digest)+"  ISO-WCX-"+std::string(tag)+".zip\n";
    return {s.begin(),s.end()};
}
struct Signer {
    BCRYPT_ALG_HANDLE curve=nullptr,sha=nullptr;
    BCRYPT_KEY_HANDLE key=nullptr;
    Signer(){
        need(BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&curve,BCRYPT_ECDSA_P256_ALGORITHM,nullptr,0)),"curve");
        need(BCRYPT_SUCCESS(BCryptGenerateKeyPair(curve,&key,256,0)),"key");
        need(BCRYPT_SUCCESS(BCryptFinalizeKeyPair(key,0)),"finalize");
        need(BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&sha,BCRYPT_SHA256_ALGORITHM,nullptr,0)),"sha");
    }
    ~Signer(){if(key)BCryptDestroyKey(key);if(curve)BCryptCloseAlgorithmProvider(curve,0);
        if(sha)BCryptCloseAlgorithmProvider(sha,0);}
    std::string pin() {
        std::array<UCHAR,sizeof(BCRYPT_ECCKEY_BLOB)+64> blob{};
        ULONG n=0;
        need(BCRYPT_SUCCESS(BCryptExportKey(key,nullptr,BCRYPT_ECCPUBLIC_BLOB,blob.data(),
             static_cast<ULONG>(blob.size()),&n,0)) && n==blob.size(),"export public key");
        std::string hex;
        constexpr char d[]="0123456789abcdef";
        for(std::size_t i=sizeof(BCRYPT_ECCKEY_BLOB);i<blob.size();++i){
            hex+=d[blob[i]>>4];hex+=d[blob[i]&15];
        }
        return hex;
    }
    Bytes sign(const Bytes& data){
        BCRYPT_HASH_HANDLE hash=nullptr;
        need(BCRYPT_SUCCESS(BCryptCreateHash(sha,&hash,nullptr,0,nullptr,0,0)),"hash");
        const auto ok=BCryptHashData(hash,const_cast<PUCHAR>(data.data()),static_cast<ULONG>(data.size()),0);
        std::array<UCHAR,32> digest{};
        const auto end=BCryptFinishHash(hash,digest.data(),32,0);
        BCryptDestroyHash(hash);
        need(BCRYPT_SUCCESS(ok) && BCRYPT_SUCCESS(end),"hash data");
        Bytes sig(64);ULONG n=0;
        need(BCRYPT_SUCCESS(BCryptSignHash(key,nullptr,digest.data(),32,sig.data(),64,&n,0))
             && n==64,"sign");
        return sig;
    }
};
}
int wmain(int argc,wchar_t** argv){
    try{
        need(argc==3,"usage: old ZIP new ZIP");
        const auto a=read(argv[1]),b=read(argv[2]);
        const ApprovedUpgrade ok{"v0.21.4","v0.21.5",
            "3af30518a3974e98c74bd59c94808c1e477fba5ebbe62f144e3d238c4a7fac40",
            "14048c39bd994e46d45222f75dbfb0f144f7ff0a1656a69d989f338fcd8c0c7e",true};
        const auto ma=manifest(ok.previous_tag,ok.previous_sha256);
        const auto mb=manifest(ok.candidate_tag,ok.candidate_sha256);
        const ReleaseProof old{a,ma,{}},next{b,mb,{}};
        auto check=[&](const ApprovedUpgrade& approval,std::string_view installed,std::string_view pin,
                       ReleaseProof previous,ReleaseProof candidate,bool expected){
            bool accepted=false;
            try {
                const auto pair=verify_worker_packages(approval,installed,pin,previous,candidate);
                accepted=pair.previous.size()==15 && pair.candidate.size()==15;
            }catch(const std::runtime_error&){if(expected)throw;}
            need(accepted==expected,"unexpected worker verification result");
        };
        check(ok,"v0.21.4","",old,next,true);
        auto bad=ok;bad.checksum_only_consent=false;
        check(bad,"v0.21.4","",old,next,false);
        check(ok,"v0.21.4","bad pin",old,next,false);
        check(ok,"v0.21.3","",old,next,false);
        bad=ok;bad.candidate_tag="v0.21.4";check(bad,"v0.21.4","",old,next,false);
        bad=ok;bad.candidate_tag="v0.021.5";check(bad,"v0.21.4","",old,next,false);
        bad=ok;bad.candidate_sha256=std::string(64,'0');check(bad,"v0.21.4","",old,next,false);
        auto tampered=b;tampered.back()^=1;
        check(ok,"v0.21.4","",old,{tampered,mb,{}},false);
        auto dup=mb;dup.insert(dup.end(),mb.begin(),mb.end());
        check(ok,"v0.21.4","",old,{b,dup,{}},false);
        check(ok,"v0.21.4","",next,old,false);
        Signer signer;
        const auto pin=signer.pin();
        const auto sa=signer.sign(ma),sb=signer.sign(mb);
        const ReleaseProof signed_old{a,ma,sa},signed_next{b,mb,sb};
        bad=ok;bad.checksum_only_consent=false;
        check(bad,"v0.21.4",pin,signed_old,signed_next,true);
        check(ok,"v0.21.4",pin,old,signed_next,false);
        check(ok,"v0.21.4",pin,signed_old,next,false);
        auto wrong=sb;wrong[0]^=1;
        check(ok,"v0.21.4",pin,signed_old,{b,mb,wrong},false);
        check(ok,"v0.21.4",pin,signed_old,{tampered,mb,sb},false);
        Signer other;
        check(ok,"v0.21.4",other.pin(),signed_old,signed_next,false);
        std::cout<<"PASS: exact old/new worker verification, explicit checksum consent, both signatures required, wrong version/digest/pin and tamper refusal\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
