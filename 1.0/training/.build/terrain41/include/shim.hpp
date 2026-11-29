#pragma once
using uint32_t=unsigned; using uint64_t=unsigned long long; using size_t=decltype(sizeof(0));
namespace std {
template<class T> constexpr T min(T a,T b) {return a<b?a:b;}
template<class T> constexpr T max(T a,T b) {return a>b?a:b;}
constexpr int abs(int a) {return a<0?-a:a;}
template<class I,class T> constexpr void fill(I a,I b,T v){while(a!=b)*a++=v;}
template<class I,class O> constexpr void copy(I a,I b,O c){while(a!=b)*c++=*a++;}
template<class I> constexpr void reverse(I a,I b){while(a!=b && a!=--b){auto v=*a;*a++=*b;*b=v;}}
template<class I,class F> constexpr void stable_sort(I a,I b,F f){for(I i=a;i!=b;++i){auto v=*i;I j=i;while(j!=a && f(v,*(j-1))){*j=*(j-1);--j;}*j=v;}}
template<class T> struct vector{
  T buf[8]{}; int n=0; constexpr vector()=default; constexpr explicit vector(T v){push_back(v);}
  constexpr T* begin(){return buf;} constexpr const T* begin()const{return buf;}
  constexpr T* end(){return buf+n;} constexpr const T* end()const{return buf+n;}
  constexpr T* data(){return buf;} constexpr int size()const{return n;}
  constexpr void clear(){n=0;} constexpr bool empty()const{return n==0;}
  constexpr T& front(){return buf[0];} constexpr T operator[](int i) const{return buf[i];}
  constexpr void erase(T* p){for(;p+1!=end();++p)*p=*(p+1);--n;}
  constexpr void assign(const T*a,const T*b){n=0;while(a!=b)push_back(*a++);}
  constexpr void push_back(T v){buf[n++]=v;} constexpr void swap(vector& v){auto t=v;v=*this;*this=t;}
};
struct string { static constexpr size_t npos=~size_t(0); string()=default; string(const char*); unsigned long long find(char)const; unsigned long long size()const; char operator[](int)const; };
bool operator==(const string&,const string&); bool operator!=(const string&,const string&);
struct istream {template<class T> istream& operator>>(T&); explicit operator bool()const; void tie(void*);};
struct ostream {template<class T> ostream& operator<<(T);}; extern istream cin; extern ostream cout, cerr; void endl();
struct ios {static void sync_with_stdio(bool);};
struct milli{};
namespace chrono {
struct steady_clock {struct time_point{}; static time_point now();};
int operator-(steady_clock::time_point,steady_clock::time_point);
template<class D,class R> struct duration {duration(int); D count();};
}
}
