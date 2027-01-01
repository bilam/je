#!/bin/bash
# copy binaries to release folder

jgit=..
jplatform=android
mkdir -p $jgit/release/$jplatform/j32/armeabi-v7a
mkdir -p $jgit/release/$jplatform/j64/x86_64
mkdir -p $jgit/release/$jplatform/j64/arm64-v8a
rm -f $jgit/release/$jplatform/j32/armeabi-v7a/*
rm -f $jgit/release/$jplatform/j64/x86_64/*
rm -f $jgit/release/$jplatform/j64/arm64-v8a/*

cp $jgit/android/libs/armeabi-v7a/* $jgit/release/$jplatform/j32/armeabi-v7a/.
cp $jgit/android/libs/x86_64/* $jgit/release/$jplatform/j64/x86_64/.
cp $jgit/android/libs/arm64-v8a/* $jgit/release/$jplatform/j64/arm64-v8a/.
