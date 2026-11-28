
void readGrid(int[] grid) {
 Console.ReadLine();
 for(int y=0;y<H;y++){string row=Console.ReadLine();for(int x=0;x<W;x++)grid[y*W+x]=row[x]=='.'?-1:row[x]-'0';}
}
int mode;
void Play(string[] args) {
 timed=args.Length==0 || args.Length>2;mode=args.Length>0?int.Parse(args[0]):0;
 if(mode==1||mode==4){cfg.positionWeight=4;cfg.frontierRate=1.25;} if(mode==2){cfg.positionWeight=0;cfg.frontierRate=1.25;} if(mode==3){cfg.positionWeight=2;cfg.frontierRate=0;} cfg.refinementTrials=args.Length>1?int.Parse(args[1]):18000;
 var init=Console.ReadLine().Split(' ');W=int.Parse(init[1]);H=int.Parse(init[2]);MAX_TURNS=int.Parse(init[3]);N=int.Parse(init[4]);ME=int.Parse(init[5]);
 margin=N>2 && mode!=4?1:0;overhead=Math.Max(6,Math.Min(20, Math.Min(W,H)*0.5));
 Fill(prot,W*H,-1);
 for(int i=0;i<N;i++){var line=Console.ReadLine().Split(' ');int p=int.Parse(line[1]);spx[p]=int.Parse(line[2]);spy[p]=int.Parse(line[3]);
 for(int y=spy[p]-1;y<=spy[p]+1;y++)for(int x=spx[p]-1;x<=spx[p]+1;x++)if(inb(x,y))prot[y*W+x]=p;}
 for(int k=0;k<W*H;k++)for(int d=0;d<4;d++){int x=k%W+DX[d],y=k/W+DY[d];adj[k][d]=inb(x,y)?y*W+x:-1;}
 string turn; while((turn=Console.ReadLine())!=null) {
 watch.Restart();turnNo=int.Parse(turn.Split(' ')[1]);
 for(int i=0;i<N;i++){var row=Console.ReadLine().Split(' ');int id=int.Parse(row[1]);pl[id]=new Player{x=int.Parse(row[2]),y=int.Parse(row[3]),dir=DC.IndexOf(row[4]),tl=int.Parse(row[5]),area=int.Parse(row[6]),deaths=int.Parse(row[7])};}
 readGrid(own);readGrid(trl);Console.ReadLine();int d=decide();Console.WriteLine(turnNo+" "+DC[d]);}
}
public static void Main(string[] args){new Bot().Play(args);}
}

