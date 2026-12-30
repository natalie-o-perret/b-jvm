// Feed one benchmark JSON object per line. Each point covers one run.
import {readFileSync} from 'node:fs';

const runs = readFileSync(0, 'utf8').trim().split(/\r?\n/).filter(Boolean).map(line => JSON.parse(line));
if (!runs.length) throw new Error('No benchmark history');
const iterations = runs[0].iterations;
const sieveLimit = runs.find(run => run.results.sieve)?.sieveLimit;
const cases = {sequential: '#006daa', batched: '#b74922', overloaded: '#137750'};
const valid = result => Number.isFinite(result?.medianMs) && result.medianMs >= 0;
for (const run of runs) {
    if (!Number.isSafeInteger(iterations) || iterations < 1 || run.iterations !== iterations ||
        !Object.keys(cases).every(name => valid(run.results[name])) ||
        (run.results.sieve && (!Number.isSafeInteger(sieveLimit) || sieveLimit < 2 || run.sieveLimit !== sieveLimit ||
            !valid(run.results.sieve)))) throw new Error('Incompatible benchmark samples');
}

const width = Math.max(660, 120 * runs.length + 100);
const height = sieveLimit ? 565 : 315;
const x = i => runs.length === 1 ? width / 2 : 100 + i * (width - 205) / (runs.length - 1);
console.log(`<svg xmlns="http://www.w3.org/2000/svg" width="${width}" height="${height}" font-family="sans-serif" font-size="13">
<rect width="100%" height="100%" fill="white"/>`);

function plot(top, title, series) {
    const values = runs.flatMap(run => Object.keys(series).map(name => run.results[name]?.medianMs || 0));
    const limit = Math.max(1, Math.ceil(Math.max(...values)));
    const y = ms => top + 240 - 190 * ms / limit;
    console.log(`<text x="15" y="${top + 25}">${title}</text>`);
    for (let i = 0; i <= 4; ++i) {
        const ms = limit * i / 4;
        console.log(`<path d="M50 ${y(ms)} H${width - 20}" stroke="#ddd"/>
        <text x="45" y="${y(ms) + 4}" text-anchor="end">${ms}</text>`);
    }
    for (const [i, name] of Object.keys(series).entries()) {
        const colour = series[name];
        const points = runs.flatMap((run, j) => run.results[name] ? [[x(j), y(run.results[name].medianMs)]] : []);
        console.log(`<g fill="${colour}"><text x="${300 + i * 120}" y="${top + 25}">${name}</text>
        <polyline stroke="${colour}" stroke-width="2" fill="none" points="${points.join(' ')}"/>`);
        for (const [cx, cy] of points) console.log(`<circle cx="${cx}" cy="${cy}" r="3"/>`);
        console.log('</g>');
    }
}

plot(0, `Bridge · median ms per ${iterations} calls`, cases);
if (sieveLimit) plot(250, `CPU · median ms for primes below ${sieveLimit}`, {sieve: '#733da6'});
runs.forEach((run, i) => {
    const revision = String(run.revision ?? 'local').replace(/[^\w.-]/g, '').slice(0, 15);
    const date = run.date ? new Date(run.date).toISOString().slice(0, 10) : '';
    console.log(`<g text-anchor="middle"><text x="${x(i)}" y="${height - 44}">${revision}</text>
    <text x="${x(i)}" y="${height - 26}">${date}</text></g>`);
});
console.log('</svg>');
