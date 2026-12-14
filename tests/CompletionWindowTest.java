package com.jinn.aim.pipeline;
import java.util.ArrayDeque;
import java.util.Random;
public class CompletionWindowTest {
    public static void main(String[] args) {
        CompletionWindow w = new CompletionWindow();
        Random rand = new Random(123);
        for (int step : new int[]{50000000,1000000,5000000}) {
            w.reset();
            ArrayDeque<Long> times = new ArrayDeque<>();
            long t=0;
            int peak=0;
            for(int i=0;i<30000;i++) {
                w.complete(t);
                while(!times.isEmpty() && t-times.peek()>=1000000000L)times.remove();
                times.add(t);
                peak=Math.max(peak,times.size());
                if(w.current()!=(t>=1000000000L?times.size():0) || w.peak()!=(t>=1000000000L?peak:0))
                    throw new AssertionError();
                t+=i<3000?step:rand.nextInt(step*2);
            }
        }
        System.out.println("90000 windows passed");
    }
}
