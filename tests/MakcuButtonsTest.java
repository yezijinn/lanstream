package com.jinn.aim.device.makcu;

import java.util.ArrayList;
import java.util.List;

public final class MakcuButtonsTest {
    public static void main(String[] args) {
        byte[] input = {'k','m','.', 'm','o','v','e','(',')',13,10,
                'k','k','m','.',1,13,10,'k','m','.',0,'k','m','.',16,'k','m','.',0};
        for(int width=1;width<=input.length;width++){
            var result=new ArrayList<Integer>();
            var parser=new MakcuButtons(result::add);
            for(int i=0;i<input.length;i+=width){
                int end=Math.min(input.length,i+width);
                parser.accept(java.util.Arrays.copyOfRange(input,i,end),end-i);
            }
            if(!result.equals(List.of(1,0,16,0))) throw new AssertionError(result);
        }
        System.out.println("MAKCU split/coalesced/echo cases OK");
    }
}
