using System;
using System.Linq;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
class Bot {
const int MAXC=2304,SIDE=48,INF=1000000000;
int[] DX={0,0,-1,1},DY={-1,1,0,0};
const string DC="UDLR";
int W,H,MAX_TURNS,N,ME,turnNo;
int[] spx=new int[4],spy=new int[4],own=new int[MAXC],trl=new int[MAXC],prot=new int[MAXC],hd=new int[MAXC],deMin=new int[MAXC],Te=new int[4];
int[][] adj=Enumerable.Range(0,MAXC).Select(i=>new int[4]).ToArray(), deE=Enumerable.Range(0,4).Select(i=>new int[MAXC]).ToArray();
struct Player {public int x,y,dir,tl,area,deaths;}
Player[] pl=new Player[4]; int minDeEx,margin; double EW=2.5,overhead,budget=180;
class Cfg {public double positionWeight=4.0,frontierRate=1.25; public double cutBase=6.0,cutPerTrailCell=1.5;public int cutTargets=8,refinementTrials=96;}
Cfg cfg=new Cfg();
List<int> myTrail=new List<int>();
struct Leg {public int d,len;public Leg(int a,int b){d=a;len=b;}}
uint state=2463534242u;
int axisLimit(int d){return (d<2?H:W)-1;}
int head(int p){return pl[p].x+pl[p].y*W;}
bool inb(int x,int y){return x>=0&&x<W&&y>=0&&y<H;}
bool decSaved(){Leg l=savedLoop[0];l.len--;savedLoop[0]=l;return l.len==0;}
static void Fill(int[] a,int n,int v){for(int i=0;i<n;++i)a[i]=v;}
static int Pop(ulong v){v-=((v>>1)&0x5555555555555555UL);v=(v&0x3333333333333333UL)+((v>>2)&0x3333333333333333UL);return (int)((((v+(v>>4))&0x0F0F0F0F0F0F0F0FUL)*0x0101010101010101UL)>>56);}
Stopwatch watch=new Stopwatch();bool timed;double elapsedMs(){return timed?watch.Elapsed.TotalMilliseconds:0;}
Sim sharedSim=new Sim();ulong[] sharedWall=new ulong[48],sharedReach=new ulong[48];
AttackTree[] sharedTrees={new AttackTree(),new AttackTree(),new AttackTree(),new AttackTree()};

