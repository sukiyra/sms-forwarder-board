setInterval(function(){if(!S.auth)return;var prof=(S.sim&&S.sim.profile)||'';if(prof){var el=$('#activeProfileName');if(el&&el.textContent!==prof)el.textContent=prof;try{if(localStorage.getItem('lastSimProf')!==prof)localStorage.setItem('lastSimProf',prof)}catch(_){}}},1000);
try{var lp=localStorage.getItem('lastSimProf');if(lp){setText('#topSim',lp);setText('#activeProfileName',lp)}}catch(_){}
