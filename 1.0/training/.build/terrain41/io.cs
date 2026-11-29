static void Fill(int[] a,int v){for(int j=0;j<a.Length;j++)a[j]=v;}
static int Pop(ulong v){v-=((v>>1)&0x5555555555555555UL);v=(v&0x3333333333333333UL)+((v>>2)&0x3333333333333333UL);return (int)((((v+(v>>4))&0x0F0F0F0F0F0F0F0FUL)*0x0101010101010101UL)>>56);}
void ReadLayer(int[] a){Console.ReadLine();for(int y=0;y<SIDE;y++){string row=Console.ReadLine();for(int x=0;x<SIDE;x++)a[y*SIDE+x]=row[x]=='.'?-1:row[x]-'0';}}
void Run(){
 if(Console.ReadLine()!="INIT")return;var info=Console.ReadLine().Split(' ');
 if(info[0]!="41"||info[1]!="41"||info[2]!="600"||info[3]!="2")return;
 me=int.Parse(info[4]);opponent=1-me;moveLimit=int.Parse(info[5]);initLimit=int.Parse(info[6]);Fill(protectedBy,-1);
 for(int i=0;i<2;i++){var r=Console.ReadLine().Split(' ');int id=int.Parse(r[1]),x=int.Parse(r[2]),y=int.Parse(r[3]);spawn[id]=y*SIDE+x;
 for(int yy=Math.Max(0,y-1);yy<=Math.Min(SIDE-1,y+1);yy++)for(int xx=Math.Max(0,x-1);xx<=Math.Min(SIDE-1,x+1);xx++)protectedBy[yy*SIDE+xx]=id;}
 buildMovement();string line;
 while((line=Console.ReadLine())!=null){
 if(line=="TERRAIN"){for(int y=0;y<SIDE;y++){string row=Console.ReadLine();for(int x=0;x<SIDE;x++)terrain[y*SIDE+x]=".3+#".IndexOf(row[x]);}buildMovement();continue;}
 clock.Restart();turnNumber=int.Parse(line.Split(' ')[1]);
 for(int i=0;i<2;i++){var r=Console.ReadLine().Split(' ');player[int.Parse(r[1])]=new Player(int.Parse(r[3])*SIDE+int.Parse(r[2]),DIRECTIONS.IndexOf(r[4]),int.Parse(r[5]),int.Parse(r[6]),int.Parse(r[7]));}
 ReadLayer(owner);ReadLayer(trail);Console.ReadLine();if(turnNumber==0)computeThreat(spawn[opponent],-1,respawnTouch);
 budgetMs=settings.timeFraction*Math.Min(50,turnNumber==0?Math.Min(moveLimit,initLimit):moveLimit);
 int d=chooseMove();Console.WriteLine(turnNumber+" "+DIRECTIONS[d]);}
}
public static void Main(){new Bot().Run();}
}

